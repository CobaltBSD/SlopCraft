/* server_send.c - the clientbound play packets (SPacket*.writePacketData) and the three broadcast helpers of
 * PlayerList (sendPacketToAllPlayers / sendPacketToAllPlayersInDimension / sendToAllNearExcept).
 *
 * Every writer here takes a ServerPlayer and does nothing for the host of a LAN world (sp->c == NULL): the host
 * plays through the local client, which reads the world directly, so vanilla's integrated server sends it nothing
 * either.  sv_pkt is NetHandlerPlayServer.sendPacket, including its one piece of logic: SPacketChat is dropped for
 * a client whose EnumChatVisibility says it does not want that ChatType.
 *
 * Packets that belong to a slice that is not implemented yet (scoreboard, advancements, the recipe book and the
 * statistics reply) are no-ops here rather than absent, so the call sites can already be written the vanilla way.
 * See server.h for the file layout and docs/parity/server.md for what is implemented. */
#include "server_internal.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ NetHandlerPlayServer.sendPacket */
void sv_pkt(ServerPlayer *sp, int id, Buf *b) {
    if (!sp || !sp->c || sp->c->conn.closed) { buf_free(b); return; }
    /* EnumChatVisibility: HIDDEN (2) takes only GAME_INFO, SYSTEM (1) takes only system messages. The chat type is
     * the last byte of the payload, which is how SPacketChat is laid out. */
    if (id == SP_CHAT && b->len) {
        int type = b->data[b->len - 1];
        int vis = sp->settings.chat_visibility;
        if (vis == 2 && type != CHAT_GAME_INFO) { buf_free(b); return; }
        if (vis == 1 && type == CHAT_CHAT) { buf_free(b); return; }
    }
    sv_send(sp->c, id, b);
    buf_free(b);
}

/* ------------------------------------------------------------------ PlayerList broadcasts */
void sv_send_all(int id, const Buf *b) {
    for (int i = 0; i < g_server.player_count; i++) {
        Buf c = {0};
        pw_bytes(&c, b->data, b->len);
        sv_pkt(g_server.players[i], id, &c);
    }
}

void sv_send_all_in_dim(int dim, int id, const Buf *b) {
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->p || sp->p->e.dimension != dim) continue;
        Buf c = {0};
        pw_bytes(&c, b->data, b->len);
        sv_pkt(sp, id, &c);
    }
}

/* PlayerList.sendToAllNearExcept: the square-distance test vanilla uses, with the same "except" player skipped */
void sv_send_near(ServerPlayer *except, double x, double y, double z, double range, int dim, int id, const Buf *b) {
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (sp == except || !sp->p || sp->p->e.dimension != dim) continue;
        double dx = x - sp->p->e.posX, dy = y - sp->p->e.posY, dz = z - sp->p->e.posZ;
        if (dx * dx + dy * dy + dz * dz >= range * range) continue;
        Buf c = {0};
        pw_bytes(&c, b->data, b->len);
        sv_pkt(sp, id, &c);
    }
}

/* ------------------------------------------------------------------ the join sequence */
void sv_send_join_game(ServerPlayer *sp) {
    World *w = sp->p->e.world;
    int gt = sp->p->game_type;
    Buf b = {0};
    pw_i32(&b, sp->p->e.id);
    pw_u8(&b, gt | (w->info.hardcore ? 8 : 0));
    pw_i32(&b, w->dimension);
    pw_u8(&b, w->info.difficulty);
    pw_u8(&b, g_server.max_players);
    pw_string(&b, w->info.generator_name[0] ? w->info.generator_name : "default");
    pw_bool(&b, gamerule_int(w, "reducedDebugInfo", 0));
    sv_pkt(sp, SP_JOIN_GAME, &b);
}

/* SPacketCustomPayload("MC|Brand", buffer.writeString(getServerModName())) */
void sv_send_brand(ServerPlayer *sp) {
    Buf payload = {0};
    pw_string(&payload, "vanilla");
    Buf b = {0};
    pw_string(&b, "MC|Brand");
    pw_bytes(&b, payload.data, payload.len);
    buf_free(&payload);
    sv_pkt(sp, SP_CUSTOM_PAYLOAD, &b);
}

void sv_send_difficulty(ServerPlayer *sp) {
    World *w = sp->p->e.world;
    Buf b = {0};
    pw_u8(&b, w->info.difficulty);
    pw_bool(&b, w->info.difficulty_locked);
    sv_pkt(sp, SP_SERVER_DIFFICULTY, &b);
}

void sv_send_abilities(ServerPlayer *sp) {
    Player *p = sp->p;
    int flags = 0;
    if (p->disable_damage) flags |= 1;
    if (p->is_flying) flags |= 2;
    if (p->allow_flying) flags |= 4;
    if (p->is_creative) flags |= 8;
    Buf b = {0};
    pw_u8(&b, flags);
    pw_f32(&b, p->fly_speed);
    pw_f32(&b, p->walk_speed);
    sv_pkt(sp, SP_PLAYER_ABILITIES, &b);
    sp->last_caps = flags;
}

void sv_send_held_item(ServerPlayer *sp) {
    Buf b = {0};
    pw_u8(&b, sp->p->current_item);
    sv_pkt(sp, SP_HELD_ITEM_CHANGE, &b);
    sp->last_held_slot = sp->p->current_item;
    sp->held_known = 1;
}

/* EntityPlayerMP.sendPlayerAbilities' sibling: PlayerList.sendPlayerPermissionLevel sends status 24 + level */
void sv_send_entity_status_self(ServerPlayer *sp, int status) {
    Buf b = {0};
    pw_i32(&b, sp->p->e.id);
    pw_u8(&b, status);
    sv_pkt(sp, SP_ENTITY_STATUS, &b);
}

void sv_send_time(ServerPlayer *sp, World *w) {
    int64_t wt = w->info.world_time;
    if (!gamerule_int(w, "doDaylightCycle", 1)) { wt = -wt; if (wt == 0) wt = -1; }
    Buf b = {0};
    pw_i64(&b, w->info.total_time);
    pw_i64(&b, wt);
    sv_pkt(sp, SP_TIME_UPDATE, &b);
}

void sv_send_spawn_position(ServerPlayer *sp, World *w) {
    Buf b = {0};
    pw_position(&b, w->info.spawn_x, w->info.spawn_y, w->info.spawn_z);
    sv_pkt(sp, SP_SPAWN_POSITION, &b);
}

void sv_send_game_state(ServerPlayer *sp, int reason, float value) {
    Buf b = {0};
    pw_u8(&b, reason);
    pw_f32(&b, value);
    sv_pkt(sp, SP_CHANGE_GAME_STATE, &b);
}

/* SPacketWorldBorder(INITIALIZE) for the default border: WorldBorder's constructor values */
void sv_send_world_border_init(ServerPlayer *sp) {
    Buf b = {0};
    pw_varint(&b, 3);            /* Action.INITIALIZE */
    pw_f64(&b, 0.0);             /* centerX */
    pw_f64(&b, 0.0);             /* centerZ */
    pw_f64(&b, 6.0e7);           /* diameter */
    pw_f64(&b, 6.0e7);           /* targetSize */
    pw_varlong(&b, 0);           /* timeUntilTarget */
    pw_varint(&b, 29999984);     /* WorldBorder.getSize */
    pw_varint(&b, 5);            /* warningDistance */
    pw_varint(&b, 15);           /* warningTime */
    sv_pkt(sp, SP_WORLD_BORDER, &b);
}

void sv_send_health(ServerPlayer *sp) {
    Player *p = sp->p;
    Buf b = {0};
    pw_f32(&b, p->e.health);
    pw_varint(&b, p->food.food_level);
    pw_f32(&b, p->food.saturation);
    sv_pkt(sp, SP_UPDATE_HEALTH, &b);
    sp->last_health = p->e.health;
    sp->last_food = p->food.food_level;
    sp->last_saturation_zero = p->food.saturation == 0.0f;
}

void sv_send_experience(ServerPlayer *sp) {
    Player *p = sp->p;
    Buf b = {0};
    pw_f32(&b, p->xp);
    pw_varint(&b, p->xp_level);
    pw_varint(&b, p->xp_total);
    sv_pkt(sp, SP_SET_EXPERIENCE, &b);
    sp->last_xp_total = p->xp_total;
    sp->last_xp_level = p->xp_level;
    sp->last_experience = p->xp_total;
}

/* ------------------------------------------------------------------ SPacketPlayerListItem */
static void player_list_packet(Buf *b, int action, ServerPlayer *who) {
    pw_varint(b, action);
    pw_varint(b, 1);                     /* one AddPlayerData */
    pw_uuid(b, who->uuid);
    switch (action) {
    case 0:                              /* ADD_PLAYER */
        pw_string(b, who->name);
        pw_varint(b, 0);                 /* no GameProfile properties: offline profiles carry none */
        pw_varint(b, who->p ? who->p->game_type : 0);
        pw_varint(b, who->ping);
        pw_bool(b, 0);                   /* no display name */
        break;
    case 1:                              /* UPDATE_GAME_MODE */
        pw_varint(b, who->p ? who->p->game_type : 0);
        break;
    case 2:                              /* UPDATE_LATENCY */
        pw_varint(b, who->ping);
        break;
    case 4:                              /* REMOVE_PLAYER */
        break;
    }
}

void sv_send_player_list_add(ServerPlayer *to, ServerPlayer *who) {
    Buf b = {0};
    player_list_packet(&b, 0, who);
    sv_pkt(to, SP_PLAYER_LIST_ITEM, &b);
}

void sv_send_player_list_remove(ServerPlayer *to, ServerPlayer *who) {
    Buf b = {0};
    player_list_packet(&b, 4, who);
    sv_pkt(to, SP_PLAYER_LIST_ITEM, &b);
}

void sv_send_player_list_gamemode(ServerPlayer *to, ServerPlayer *who) {
    Buf b = {0};
    player_list_packet(&b, 1, who);
    sv_pkt(to, SP_PLAYER_LIST_ITEM, &b);
}

/* MinecraftServer.updateTimeLightAndEntities: one player's latency is broadcast every 600 ticks, round robin */
void sv_broadcast_player_list_latency(void) {
    if (g_server.player_count <= 0) return;
    if (g_server.player_ping_index >= g_server.player_count) g_server.player_ping_index = 0;
    ServerPlayer *who = g_server.players[g_server.player_ping_index++];
    Buf b = {0};
    player_list_packet(&b, 2, who);
    sv_send_all(SP_PLAYER_LIST_ITEM, &b);
    buf_free(&b);
}

/* ------------------------------------------------------------------ world events, sounds and particles */
void sv_send_effect_packet(ServerPlayer *sp, int type, int x, int y, int z, int data, int global) {
    Buf b = {0};
    pw_i32(&b, type);
    pw_position(&b, x, y, z);
    pw_i32(&b, data);
    pw_bool(&b, global);
    sv_pkt(sp, SP_EFFECT, &b);
}

void sv_send_sound(ServerPlayer *sp, int sound_id, int category, double x, double y, double z, float vol, float pitch) {
    Buf b = {0};
    pw_varint(&b, sound_id);
    pw_varint(&b, category);
    pw_i32(&b, (int32_t)(x * 8.0));       /* SPacketSoundEffect: fixed point, 1/8 block */
    pw_i32(&b, (int32_t)(y * 8.0));
    pw_i32(&b, (int32_t)(z * 8.0));
    pw_f32(&b, vol);
    pw_f32(&b, pitch);
    sv_pkt(sp, SP_SOUND_EFFECT, &b);
}

void sv_send_custom_sound(ServerPlayer *sp, const char *name, int category, double x, double y, double z, float vol, float pitch) {
    Buf b = {0};
    pw_string(&b, name);
    pw_varint(&b, category);
    pw_i32(&b, (int32_t)(x * 8.0));
    pw_i32(&b, (int32_t)(y * 8.0));
    pw_i32(&b, (int32_t)(z * 8.0));
    pw_f32(&b, vol);
    pw_f32(&b, pitch);
    sv_pkt(sp, SP_CUSTOM_SOUND, &b);
}

void sv_send_particles(ServerPlayer *sp, int type, int long_distance, double x, double y, double z,
                       float ox, float oy, float oz, float speed, int count, const int *args, int nargs) {
    Buf b = {0};
    pw_i32(&b, type);
    pw_bool(&b, long_distance);
    pw_f32(&b, (float)x);
    pw_f32(&b, (float)y);
    pw_f32(&b, (float)z);
    pw_f32(&b, ox);
    pw_f32(&b, oy);
    pw_f32(&b, oz);
    pw_f32(&b, speed);
    pw_i32(&b, count);
    for (int i = 0; i < nargs; i++) pw_varint(&b, args[i]);
    sv_pkt(sp, SP_PARTICLES, &b);
}

/* ================================================================== ServerWorldEventHandler
 * IWorldEventListener on the server side: the sounds, world events and particles the world code raises become
 * packets to the players who should hear or see them, exactly where vanilla's ServerWorldEventHandler turns them
 * into PlayerList.sendToAllNearExcept / sendPacketToAllPlayers.
 *
 * The hooks chain in front of whatever the client installed (game.c's hook_play_sound and friends). Those still
 * run for the WorldClient's own effects, whose guard drops anything from another World; everything a world the
 * server owns raises goes out as packets instead, and single player's own player, being a client on the other end
 * of the pipe, gets them like anybody else. */
static EventHooks sv_prev_events;

/* SoundEvent.REGISTRY lookups happen for every footstep, and the registry is a 4096-entry linear scan, so the
 * answers are remembered in a small direct-mapped cache keyed by the name. */
static int sv_sound_id_cached(const char *name) {
    static struct { const char *name; int id; } cache[64];
    if (!name || !name[0]) return -1;
    unsigned h = 2166136261u;
    for (const unsigned char *q = (const unsigned char *)name; *q; q++) h = (h ^ *q) * 16777619u;
    unsigned slot = h & 63u;
    if (cache[slot].name && !strcmp(cache[slot].name, name)) return cache[slot].id;
    int id = sv_sound_id(name);
    cache[slot].name = name;      /* the callers pass string literals; the strcmp above keeps a collision honest */
    cache[slot].id = id;
    return id;
}

/* does this server own the World the effect came from? False for a client world and for a world nobody is hosting */
static int sv_owns_world(World *w) { return g_server.running && w && !w->is_remote && sv_world(w->dimension) == w; }

/* Should the client's own hook still see it? Never for a world the integrated server owns: every player in it is
 * on the other end of a connection and has had the packet above, and the hook would be reaching into the sound
 * engine, the particle system and the local player's position from the server's thread. The dedicated server has
 * no client hook worth the test. */
static int sv_pass_to_client(World *w) { return !(!g_server.dedicated && sv_owns_world(w)); }

static void sv_event_sound(void *ctx, World *w, Entity *except, double x, double y, double z, const char *sound,
                           int category, float volume, float pitch) {
    if (sv_owns_world(w)) {
        /* World.playSound: the radius is 16, or 16 * volume when the sound is louder than 1 */
        double range = volume > 1.0f ? 16.0 * (double)volume : 16.0;
        ServerPlayer *skip = except ? sv_player_of(except) : NULL;
        int id = sv_sound_id_cached(sound);
        for (int i = 0; i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (sp == skip || !sp->c || !sp->p || sp->p->e.world != w) continue;
            double dx = x - sp->p->e.posX, dy = y - sp->p->e.posY, dz = z - sp->p->e.posZ;
            if (dx * dx + dy * dy + dz * dz >= range * range) continue;
            /* a name the 1.12.2 registry does not have goes out as SPacketCustomSound, as vanilla's
             * World.playSound(..., SoundEvent) cannot but playCustomSound can */
            if (id >= 0) sv_send_sound(sp, id, category, x, y, z, volume, pitch);
            else sv_send_custom_sound(sp, sound, category, x, y, z, volume, pitch);
        }
    }
    if (sv_prev_events.play_sound && sv_pass_to_client(w))
        sv_prev_events.play_sound(ctx, w, except, x, y, z, sound, category, volume, pitch);
}

static void sv_event_event(void *ctx, World *w, Entity *except, int type, int x, int y, int z, int data) {
    if (sv_owns_world(w)) {
        /* World.playBroadcastSound (1023 wither spawn, 1028 elder guardian, 1038 end gateway) reaches everybody
         * with SPacketEffect's "global" flag set; everything else is ServerWorldEventHandler's 64-block radius. */
        int global = type == 1023 || type == 1028 || type == 1038;
        ServerPlayer *skip = except ? sv_player_of(except) : NULL;
        for (int i = 0; i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (sp == skip || !sp->c || !sp->p || sp->p->e.world != w) continue;
            if (!global) {
                double dx = (double)x - sp->p->e.posX, dy = (double)y - sp->p->e.posY, dz = (double)z - sp->p->e.posZ;
                if (dx * dx + dy * dy + dz * dz >= 64.0 * 64.0) continue;
            }
            sv_send_effect_packet(sp, type, x, y, z, data, global);
        }
    }
    if (sv_prev_events.play_event && sv_pass_to_client(w)) sv_prev_events.play_event(ctx, w, except, type, x, y, z, data);
}

static void sv_event_particle(void *ctx, World *w, int type, double x, double y, double z,
                              double vx, double vy, double vz, int param) {
    if (sv_owns_world(w)) {
        /* WorldServer.spawnParticle: 16 blocks, or 256 when the caller asked for long distance. count = 0 is
         * NetHandlerPlayClient.handleParticles' "one particle moving by speed * (dx, dy, dz)" form, which is
         * exactly one spawnParticle call. */
        int long_distance = (type & PT_FLAG_LONG_DISTANCE) != 0;
        int id = type & ~PT_FLAG_LONG_DISTANCE;
        double range = long_distance ? 256.0 : 16.0;
        int args[2];
        int nargs = 0;
        if (id == PT_ITEM_CRACK) { args[nargs++] = param & 0xFFFF; args[nargs++] = param >> 16; }
        else if (id == PT_BLOCK_CRACK || id == PT_BLOCK_DUST || id == PT_FALLING_DUST) args[nargs++] = param;
        for (int i = 0; i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (!sp->c || !sp->p || sp->p->e.world != w) continue;
            double dx = x - sp->p->e.posX, dy = y - sp->p->e.posY, dz = z - sp->p->e.posZ;
            if (dx * dx + dy * dy + dz * dz >= range * range) continue;
            sv_send_particles(sp, id, long_distance, x, y, z, (float)vx, (float)vy, (float)vz, 1.0f, 0, args, nargs);
        }
    }
    if (sv_prev_events.spawn_particle && sv_pass_to_client(w))
        sv_prev_events.spawn_particle(ctx, w, type, x, y, z, vx, vy, vz, param);
}

void sv_event_hooks_install(void) {
    if (g_event_hooks.play_sound == sv_event_sound) return;
    sv_prev_events = g_event_hooks;
    g_event_hooks.play_sound = sv_event_sound;
    g_event_hooks.play_event = sv_event_event;
    g_event_hooks.spawn_particle = sv_event_particle;
}

void sv_event_hooks_remove(void) {
    if (g_event_hooks.play_sound != sv_event_sound) return;
    g_event_hooks = sv_prev_events;
    memset(&sv_prev_events, 0, sizeof sv_prev_events);
}

void sv_send_title(ServerPlayer *sp, int action, const char *json, int fade_in, int stay, int fade_out) {
    Buf b = {0};
    pw_varint(&b, action);
    if (action == 0 || action == 1) pw_string(&b, json ? json : "{\"text\":\"\"}");
    if (action == 3) { pw_i32(&b, fade_in); pw_i32(&b, stay); pw_i32(&b, fade_out); }
    sv_pkt(sp, SP_TITLE, &b);
}

void sv_send_resource_pack(ServerPlayer *sp, const char *url, const char *hash) {
    Buf b = {0};
    pw_string(&b, url ? url : "");
    pw_string(&b, hash ? hash : "");
    sv_pkt(sp, SP_RESOURCE_PACK, &b);
}

/* SoundEvent.REGISTRY, reversed through net_sound_name (net_protocol.c owns the table) */
int sv_sound_id(const char *name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < 4096; i++) {
        const char *n = net_sound_name(i);
        if (!n) continue;
        if (!strcmp(n, name)) return i;
    }
    return -1;
}

/* PlayerList.initializeConnectionToPlayer's last step: one SPacketEntityEffect per active effect of the joining
 * player itself (every other entity's effects go out with its spawn, server_track.c). */
void sv_send_effects(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    int n = entity_effect_count(&sp->p->e);
    for (int i = 0; i < n; i++) {
        PotionSpec ps;
        if (!entity_effect_at(&sp->p->e, i, &ps)) continue;
        Buf b = {0};
        sv_write_effect(&b, sp->p->e.id, ps.potion, ps.amplifier, ps.duration, ps.ambient, ps.particles);
        sv_pkt(sp, SP_ENTITY_EFFECT, &b);
    }
}

/* SPacketRespawn: the client throws its WorldClient away and builds a new one. Sent by PlayerList's
 * recreatePlayerEntity (death) and changePlayerDimension (a portal), and by nothing else - a client that gets one
 * of these loses every chunk and entity it had. */
void sv_send_respawn(ServerPlayer *sp, int dim, World *w) {
    if (!sp || !sp->p || !w) return;
    Buf b = {0};
    pw_i32(&b, dim);
    pw_u8(&b, w->info.difficulty);
    pw_u8(&b, sp->p->game_type);
    pw_string(&b, w->info.generator_name[0] ? w->info.generator_name : "default");
    sv_pkt(sp, SP_RESPAWN, &b);
}

/* ------------------------------------------------------------------ not in this slice
 * These belong to slices that are still to be written (a scoreboard / advancement / statistics slice). They are
 * no-ops so the join sequence and the command paths can already call them where vanilla does; nothing the client
 * needs to be in the world depends on them. */
/* sv_send_scoreboard / sv_send_advancements / sv_send_recipe_book / sv_send_statistics: server_progress.c */
void sv_send_tab_complete(ServerPlayer *sp, char (*list)[64], int n) { (void)sp; (void)list; (void)n; }
