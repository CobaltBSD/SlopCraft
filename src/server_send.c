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

/* SPacketCustomPayload on a channel of our own (sc.net's "SC|net") */
void sv_send_payload(ServerPlayer *sp, const char *channel, const uint8_t *data, size_t len) {
    Buf b = {0};
    pw_string(&b, channel);
    pw_bytes(&b, data, len);
    sv_pkt(sp, SP_CUSTOM_PAYLOAD, &b);
}

/* [items] ItemWrittenBook.onItemRightClick on the server: resolveContents' SPacketSetSlot(0, 36 + currentItem) for a
 * book in the main hand (only when it resolved now), then EntityPlayerMP.openBook's MC|BOpen with the hand */
void sv_send_open_book(ServerPlayer *sp, int hand, int resolved_main) {
    Player *p = sp ? sp->p : NULL;
    if (!p) return;
    if (resolved_main) {
        Buf s = {0};
        pw_u8(&s, 0);
        pw_i16(&s, 36 + p->current_item);
        pw_slot(&s, &p->main[p->current_item]);
        sv_pkt(sp, SP_SET_SLOT, &s);
    }
    Buf payload = {0};
    pw_varint(&payload, hand);                       /* PacketBuffer.writeEnumValue(EnumHand) */
    Buf b = {0};
    pw_string(&b, "MC|BOpen");
    pw_bytes(&b, payload.data, payload.len);
    buf_free(&payload);
    sv_pkt(sp, SP_CUSTOM_PAYLOAD, &b);
}

/* SPacketCustomPayload("MC|Brand", buffer.writeString(getServerModName())) */
void sv_send_brand(ServerPlayer *sp) {
    Buf payload = {0};
    pw_string(&payload, g_fml_hooks ? "fml,forge" : "vanilla");   /* getServerModName: Forge's "fml,forge" [fgmisc] */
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
    int x, y, z;
    world_spawn_point(w, &x, &y, &z);   /* WorldServer.getSpawnPoint */
    pw_position(&b, x, y, z);
    sv_pkt(sp, SP_SPAWN_POSITION, &b);
}

void sv_send_game_state(ServerPlayer *sp, int reason, float value) {
    Buf b = {0};
    pw_u8(&b, reason);
    pw_f32(&b, value);
    sv_pkt(sp, SP_CHANGE_GAME_STATE, &b);
}

/* SPacketWorldBorder(border, action).writePacketData. The constructor reads every getter whatever the action
 * (getDiameter among them, which may end a finished resize and so tell the listener first), then the action picks
 * what is written: 0 SET_SIZE, 1 LERP_SIZE, 2 SET_CENTER, 3 INITIALIZE, 4 SET_WARNING_TIME, 5 SET_WARNING_BLOCKS. */
void sv_write_world_border(Buf *b, WorldBorder *wb, int action) {
    double cx = wb_center_x(wb), cz = wb_center_z(wb), diameter = wb_diameter(wb), target = wb_target_size(wb);
    int64_t left = wb_time_until_target(wb);
    pw_varint(b, action);
    switch (action) {
    case 0: pw_f64(b, target); break;
    case 1: pw_f64(b, diameter); pw_f64(b, target); pw_varlong(b, left); break;
    case 2: pw_f64(b, cx); pw_f64(b, cz); break;
    case 3:
        pw_f64(b, cx); pw_f64(b, cz); pw_f64(b, diameter); pw_f64(b, target); pw_varlong(b, left);
        pw_varint(b, wb->world_size); pw_varint(b, wb->warning_distance); pw_varint(b, wb->warning_time);
        break;
    case 4: pw_varint(b, wb->warning_time); break;
    case 5: pw_varint(b, wb->warning_distance); break;
    }
}

/* PlayerList.updateTimeAndWeatherForPlayer: SPacketWorldBorder(INITIALIZE) of server.worlds[0]'s border - the
 * overworld's whatever world the player is in, so a player in the Nether gets the overworld's centre, which its
 * client's WorldProviderHell border then divides by 8 (and the Nether's own border, which the server collides and
 * damages with, already holds it divided once: vanilla's two do not agree, and neither do these). */
void sv_send_world_border_init(ServerPlayer *sp) {
    World *ow = server_overworld();
    WorldBorder def;
    WorldBorder *wb = ow ? world_border(ow) : NULL;
    if (!wb) { wb_init_default(&def, 0); wb = &def; }
    Buf b = {0};
    sv_write_world_border(&b, wb, 3);
    sv_pkt(sp, SP_WORLD_BORDER, &b);
}

/* The listeners on the overworld's border. PlayerList.setPlayerManager's sends every change but the damage ones to
 * all players, wherever they are, as an SPacketWorldBorder of the overworld's border; WorldServerMulti's copies the
 * change into the Nether's and the End's own borders (and a mod dimension's, from when it was made). Those worlds
 * are opened here only when somebody goes there, so what they would have received meanwhile is kept in
 * g_server.border_derived, which they start from (server_net.c). */
void sv_world_border_changed(World *w, int what, double a, double v, int64_t l) {
    (void)w;
    for (int i = 1; i < SV_MAX_WORLDS; i++)
        if (g_server.worlds[i]) wb_apply(world_border(g_server.worlds[i]), what, a, v, l);
    if (!g_server.border_derived.inited) wb_init_default(&g_server.border_derived, 0);
    wb_apply(&g_server.border_derived, what, a, v, l);
    int action = what == WB_SIZE ? 0 : what == WB_LERP ? 1 : what == WB_CENTER ? 2 : what == WB_WARNING_TIME ? 4 :
                 what == WB_WARNING_DISTANCE ? 5 : -1;
    if (action < 0) return;
    World *ow = server_overworld();
    if (!ow) return;
    Buf b = {0};
    sv_write_world_border(&b, world_border(ow), action);
    sv_send_all(SP_WORLD_BORDER, &b);
    buf_free(&b);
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

/* ServerWorldEventHandler.spawnParticle is empty: World.spawnParticle on a world the server owns shows nothing to
 * anybody, and sends nothing. Whatever a player sees of it comes from the client's own World running the same code
 * (an entity's client-side update, handleStatusUpdate, randomDisplayTick, playEvent), or from WorldServer.spawnParticle
 * (sv_world_particles). Only a world the server does not own - the client's - reaches the client's hook. */
static void sv_event_particle(void *ctx, World *w, int type, double x, double y, double z,
                              double vx, double vy, double vz, int param) {
    if (sv_owns_world(w)) return;
    if (sv_prev_events.spawn_particle) sv_prev_events.spawn_particle(ctx, w, type, x, y, z, vx, vy, vz, param);
}

/* SPacketParticles' arguments: EnumParticleTypes.getArgumentCount (ITEM_CRACK the item id and metadata, packed here
 * as id | meta << 16; BLOCK_CRACK / BLOCK_DUST / FALLING_DUST the state id; nothing for the rest) */
static int sv_particle_args(int id, int param, int args[2]) {
    if (id == PT_ITEM_CRACK) { args[0] = param & 0xFFFF; args[1] = param >> 16; return 2; }
    if (id == PT_BLOCK_CRACK || id == PT_BLOCK_DUST || id == PT_FALLING_DUST) { args[0] = param; return 1; }
    return 0;
}

/* WorldServer.sendPacketWithinDistance: the player's getPosition() - new BlockPos(posX, posY + 0.5, posZ), whole
 * blocks - against the particle's point, BlockPos.distanceSq: 32 blocks, or 512 for longDistance */
int sv_particles_in_reach(const ServerPlayer *sp, int long_distance, double x, double y, double z) {
    const Entity *pe = &sp->p->e;
    double dx = (double)floor_i(pe->posX) - x, dy = (double)floor_i(pe->posY + 0.5) - y, dz = (double)floor_i(pe->posZ) - z;
    double d = dx * dx + dy * dy + dz * dz;
    return d <= 1024.0 || (long_distance && d <= 262144.0);
}

/* WorldServer.spawnParticle(type, longDistance, x, y, z, count, dx, dy, dz, speed, args): one SPacketParticles, built
 * once with the coordinates, offsets and speed as floats, to each of the world's players in reach (playerEntities:
 * the players whose entity is in this world). only, when set, is WorldServer.spawnParticle(EntityPlayerMP, ...):
 * that player alone, under the same reach rule, whichever world it is in (sendPacketWithinDistance does not ask). */
void sv_world_particles(World *w, ServerPlayer *only, int type, int long_distance, double x, double y, double z, int count,
                        double dx, double dy, double dz, double speed, int param) {
    if (!sv_owns_world(w)) return;
    int id = type & ~PT_FLAG_LONG_DISTANCE;
    int args[2];
    int nargs = sv_particle_args(id, param, args);
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->c || !sp->p || (only ? sp != only : sp->p->e.world != w)) continue;
        if (!sv_particles_in_reach(sp, long_distance, x, y, z)) continue;
        sv_send_particles(sp, id, long_distance, x, y, z, (float)dx, (float)dy, (float)dz, (float)speed, count, args, nargs);
    }
}

static void sv_particles_hook(World *w, Entity *only, int type, int long_distance, double x, double y, double z, int count,
                              double dx, double dy, double dz, double speed, int param) {
    ServerPlayer *sp = only ? sv_player_of(only) : NULL;
    if (only && !sp) return;   /* not a player this server serves: nobody to send it to */
    sv_world_particles(w, sp, type, long_distance, x, y, z, count, dx, dy, dz, speed, param);
}

/* WorldServer.sendBlockBreakProgress -> ServerWorldEventHandler.sendBlockBreakProgress: every player of the world
 * but the breaker itself, closer than 32 blocks (from its feet), gets SPacketBlockBreakAnim. progress goes out
 * as one byte, so -1 (and anything past 9) reaches the client as a value that removes the cracks. */
void sv_send_block_break_progress(World *w, int breaker, int x, int y, int z, int progress) {
    if (!sv_owns_world(w)) return;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->c || !sp->p || sp->p->e.world != w || sp->p->e.id == breaker) continue;
        double dx = (double)x - sp->p->e.posX, dy = (double)y - sp->p->e.posY, dz = (double)z - sp->p->e.posZ;
        if (!(dx * dx + dy * dy + dz * dz < 1024.0)) continue;
        Buf b = {0};
        pw_varint(&b, breaker);
        pw_position(&b, x, y, z);
        pw_u8(&b, progress & 0xFF);
        sv_pkt(sp, SP_BLOCK_BREAK_ANIM, &b);
    }
}

static int sv_block_break_hook(World *w, int breaker, int x, int y, int z, int progress) {
    if (!sv_owns_world(w)) return 0;
    sv_send_block_break_progress(w, breaker, x, y, z, progress);
    return 1;
}

/* WorldServer.setEntityState for the statuses the damage code raises (entity.c, entity_status_broadcast) */
static void sv_status_hook(Entity *e, int status) {
    if (sv_owns_world(e->world)) sv_entity_status(e, status);
}

/* WorldServer.sendQueuedBlockEvents -> fireBlockEvent: an event the block accepted goes out as SPacketBlockAction
 * through PlayerList.sendToAllNearExcept(null, x, y, z, 64, dimension) - the chest lid, the note, the piston */
static void sv_block_event_hook(World *w, int x, int y, int z, int block, int id, int param) {
    if (!sv_owns_world(w)) return;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->c || !sp->p || sp->p->e.world != w) continue;
        double dx = (double)x - sp->p->e.posX, dy = (double)y - sp->p->e.posY, dz = (double)z - sp->p->e.posZ;
        if (dx * dx + dy * dy + dz * dz >= 64.0 * 64.0) continue;
        Buf b = {0};
        pw_position(&b, x, y, z);
        pw_u8(&b, id);
        pw_u8(&b, param);
        pw_varint(&b, block);
        sv_pkt(sp, SP_BLOCK_ACTION, &b);
    }
}

/* WorldServer.newExplosion: every player of the world closer than 64 blocks gets SPacketExplosion, carrying the
 * knockback Explosion.doExplosionA put in playerKnockbackMap for that player (zero for the others) - the client
 * applies it, since the player's motion is the client's - and the blocks the client draws the smoke of and clears */
static int sv_explosion_hook(World *w, int send, double x, double y, double z, float size, const int *blocks, int nblocks,
                             Entity *const *players, const double *knockback, int nplayers) {
    if (!sv_owns_world(w)) return 0;
    if (!send) return 1;
    int cx = (int)x, cy = (int)y, cz = (int)z;       /* SPacketExplosion.writePacketData: (int)posX */
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->c || !sp->p || sp->p->e.world != w) continue;
        Entity *pe = &sp->p->e;
        double dx = pe->posX - x, dy = pe->posY - y, dz = pe->posZ - z;
        if (dx * dx + dy * dy + dz * dz >= 4096.0) continue;
        float mx = 0.0f, my = 0.0f, mz = 0.0f;
        for (int k = 0; k < nplayers; k++)
            if (players[k] == pe) { mx = (float)knockback[k * 3]; my = (float)knockback[k * 3 + 1]; mz = (float)knockback[k * 3 + 2]; }
        Buf b = {0};
        pw_f32(&b, (float)x);
        pw_f32(&b, (float)y);
        pw_f32(&b, (float)z);
        pw_f32(&b, size);
        pw_i32(&b, nblocks);
        for (int k = 0; k < nblocks; k++) {
            pw_u8(&b, (uint8_t)(blocks[k * 3] - cx));
            pw_u8(&b, (uint8_t)(blocks[k * 3 + 1] - cy));
            pw_u8(&b, (uint8_t)(blocks[k * 3 + 2] - cz));
        }
        pw_f32(&b, mx);
        pw_f32(&b, my);
        pw_f32(&b, mz);
        sv_pkt(sp, SP_EXPLOSION, &b);
    }
    return 1;
}

/* CooldownTrackerServer: every cooldown the server starts or ends for a player goes to that player's client as
 * SPacketCooldown - the one thing that tells it an axe has disabled its shield for 100 ticks */
static void sv_cooldown_hook(Entity *player, int item, int ticks) {
    ServerPlayer *sp = sv_owns_world(player->world) ? sv_player_of(player) : NULL;
    if (!sp || !sp->c) return;
    Buf b = {0};
    pw_varint(&b, item);
    pw_varint(&b, ticks);
    sv_pkt(sp, SP_COOLDOWN, &b);
}

/* EntityPlayerMP.openEditSign, which ItemSign.onItemUse reaches through player_open_sign_editor: the sign remembers
 * who may edit it (TileEntitySign.setPlayer) and that player's client opens GuiEditSign (SPacketSignEditorOpen).
 * Anybody else - the local player of a world nobody serves - goes on to the client's own hook. */
static void (*sv_prev_open_sign)(void *ctx, Player *p, int x, int y, int z);
static void sv_open_sign_hook(void *ctx, Player *p, int x, int y, int z) {
    ServerPlayer *sp = p && g_server.running ? sv_player_of(&p->e) : NULL;
    if (sp && sp->c) {
        sp->sign_editing = 1;
        sp->sign_x = x; sp->sign_y = y; sp->sign_z = z;
        Buf b = {0};
        pw_position(&b, x, y, z);
        sv_pkt(sp, SP_SIGN_EDITOR_OPEN, &b);
        return;
    }
    if (sv_prev_open_sign) sv_prev_open_sign(ctx, p, x, y, z);
}

/* EntityPlayerMP.onCriticalHit / onEnchantmentCritical */
static void sv_critical_hook(Entity *attacker, Entity *target, int magic) {
    if (!attacker || !target || !sv_owns_world(attacker->world)) return;
    Buf b = {0};
    pw_varint(&b, target->id);
    pw_u8(&b, magic ? 5 : 4);
    sv_track_send_to_tracking(attacker, SP_ANIMATION, &b, 1);
    buf_free(&b);
}

void sv_event_hooks_install(void) {
    if (g_client_hooks.open_sign_editor != sv_open_sign_hook) {
        sv_prev_open_sign = g_client_hooks.open_sign_editor;
        g_client_hooks.open_sign_editor = sv_open_sign_hook;
    }
    if (g_event_hooks.play_sound == sv_event_sound) return;
    g_entity_status_hook = sv_status_hook;
    g_critical_hit_hook = sv_critical_hook;
    g_block_event_hook = sv_block_event_hook;
    g_block_break_progress_hook = sv_block_break_hook;
    g_explosion_hook = sv_explosion_hook;
    g_cooldown_hook = sv_cooldown_hook;
    g_server_particles_hook = sv_particles_hook;
    sv_prev_events = g_event_hooks;
    g_event_hooks.play_sound = sv_event_sound;
    g_event_hooks.play_event = sv_event_event;
    g_event_hooks.spawn_particle = sv_event_particle;
}

void sv_event_hooks_remove(void) {
    if (g_client_hooks.open_sign_editor == sv_open_sign_hook) g_client_hooks.open_sign_editor = sv_prev_open_sign;
    if (g_event_hooks.play_sound != sv_event_sound) return;
    g_entity_status_hook = NULL;
    g_critical_hit_hook = NULL;
    g_block_event_hook = NULL;
    g_block_break_progress_hook = NULL;
    g_explosion_hook = NULL;
    g_cooldown_hook = NULL;
    g_server_particles_hook = NULL;
    g_event_hooks = sv_prev_events;
    memset(&sv_prev_events, 0, sizeof sv_prev_events);
}

void sv_send_title(ServerPlayer *sp, int action, const char *json, int fade_in, int stay, int fade_out) {
    Buf b = {0};
    pw_varint(&b, action);
    /* [items] TITLE, SUBTITLE and ACTIONBAR all carry the component (SPacketTitle.writePacketData) */
    if (action == 0 || action == 1 || action == 2) pw_string(&b, json ? json : "{\"text\":\"\"}");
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
 * player itself (every other entity's effects go out with its spawn, server_track.c). The client starts with none
 * (a new WorldClient, or a respawned player), so every effect is new to it. */
void sv_send_effects(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    sp->sent_effect_count = 0;
    sv_sync_effects(sp);
}

/* EntityPlayerMP.onNewPotionEffect / onChangedPotionEffect / onFinishedPotionEffect: the player's own client hears
 * of every effect it gains (SPacketEntityEffect), every one that changes - a stronger amplifier, a longer duration
 * than the countdown left (PotionEffect.combine), other flags - and every one it loses however it goes (expiry,
 * milk, /effect clear: SPacketRemoveEntityEffect). The engine changes effects in many places, so this compares the
 * effects with what was last sent, once a tick. */
void sv_sync_effects(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    Entity *e = &sp->p->e;
    int n = entity_effect_count(e), k = 0;
    PotionSpec now[32];
    for (int i = 0; i < n && k < 32; i++) if (entity_effect_at(e, i, &now[k])) k++;
    for (int i = 0; i < k; i++) {
        int j = 0;
        while (j < sp->sent_effect_count && sp->sent_effects[j].potion != now[i].potion) j++;
        int changed = j == sp->sent_effect_count || sp->sent_effects[j].amplifier != now[i].amplifier ||
                      sp->sent_effects[j].ambient != now[i].ambient || sp->sent_effects[j].particles != now[i].particles ||
                      now[i].duration > sp->sent_effects[j].duration;
        if (!changed) continue;
        Buf b = {0};
        sv_write_effect(&b, e->id, now[i].potion, now[i].amplifier, now[i].duration, now[i].ambient, now[i].particles);
        sv_pkt(sp, SP_ENTITY_EFFECT, &b);
    }
    for (int j = 0; j < sp->sent_effect_count; j++) {
        int i = 0;
        while (i < k && now[i].potion != sp->sent_effects[j].potion) i++;
        if (i < k) continue;
        Buf b = {0};
        pw_varint(&b, e->id);
        pw_u8(&b, sp->sent_effects[j].potion);
        sv_pkt(sp, SP_REMOVE_ENTITY_EFFECT, &b);
    }
    for (int i = 0; i < k; i++) {
        sp->sent_effects[i].potion = now[i].potion;
        sp->sent_effects[i].amplifier = now[i].amplifier;
        sp->sent_effects[i].duration = now[i].duration;
        sp->sent_effects[i].ambient = now[i].ambient;
        sp->sent_effects[i].particles = now[i].particles;
    }
    sp->sent_effect_count = k;
}

/* BossInfoServer, for the two vanilla bosses: EntityWither's bar is shown to the players tracking the wither
 * (addTrackingPlayer / removeTrackingPlayer: purple, darkens the sky), the ender dragon's belongs to the End's
 * DragonFightManager and is shown to every living player within 192 blocks of (0, 128, 0) (pink, the boss music and
 * the fog). Each tick the bars a player should see are compared with what its client was sent, and the difference
 * goes out as SPacketUpdateBossInfo ADD / REMOVE / UPDATE_PCT / UPDATE_NAME, as BossInfoServer's setters send it.
 * The bar's UUID is the boss entity's own. */
static int boss_bar_of(ServerPlayer *sp, Entity *e, char *name, size_t n, float *percent, int *color, int *flags) {
    if (!e->type || e->isDead) return 0;
    /* a player World.removeEntity took out (the End's exit portal) is in neither bar's player set: the wither's
     * removeTrackingPlayer and the dragon fight's next updatePlayers (world.getPlayers) both let it go */
    if (sp->removed_from_world) return 0;
    int wither = entity_is_type(e, "wither");
    if (!wither && !entity_is_type(e, "ender_dragon")) return 0;
    Entity *pe = &sp->p->e;
    if (wither) {
        if (!sv_track_is_tracking(sp, e)) return 0;
    } else {
        double dy = pe->posY - 128.0;
        if (e->world->dimension != 1 || sp->p->dead || pe->health <= 0.0f ||
            pe->posX * pe->posX + dy * dy + pe->posZ * pe->posZ > 192.0 * 192.0) return 0;
    }
    /* the wither's bar is its display name; DragonFightManager names its bar after the dragon's custom name */
    char *json = e->custom_name && e->custom_name[0] ? sv_text_json(e->custom_name)
                                                    : sv_translate_json(wither ? "entity.WitherBoss.name" : "entity.EnderDragon.name", 0, NULL);
    snprintf(name, n, "%s", json);
    free(json);
    float max = entity_max_health(e);
    *percent = max > 0.0f ? e->health / max : 0.0f;
    if (*percent < 0.0f) *percent = 0.0f;
    *color = wither ? 5 : 0;                          /* BossInfo.Color.PURPLE / PINK */
    *flags = wither ? 1 : 2 | 4;                      /* darkenSky / playEndBossMusic | createFog */
    return 1;
}

static void boss_uuid(const Entity *e, uint8_t out[16]) {
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)((uint64_t)e->uuid_most >> (56 - 8 * i));
        out[8 + i] = (uint8_t)((uint64_t)e->uuid_least >> (56 - 8 * i));
    }
}

void sv_sync_boss_bars(ServerPlayer *sp) {
    if (!sp || !sp->c || !sp->p || !sp->p->e.world) return;
    World *w = sp->p->e.world;
    int seen[8] = {0};
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        char name[128];
        float pct;
        int color, flags;
        if (!boss_bar_of(sp, e, name, sizeof name, &pct, &color, &flags)) continue;
        int k = 0;
        while (k < sp->sent_boss_count && sp->sent_bosses[k].eid != e->id) k++;
        if (k == sp->sent_boss_count) {
            if (k == 8) continue;
            sp->sent_bosses[k].eid = e->id;
            boss_uuid(e, sp->sent_bosses[k].uuid);
            snprintf(sp->sent_bosses[k].name, sizeof sp->sent_bosses[k].name, "%s", name);
            sp->sent_bosses[k].percent = pct;
            sp->sent_boss_count++;
            Buf b = {0};
            pw_uuid(&b, sp->sent_bosses[k].uuid);
            pw_varint(&b, 0);                         /* ADD */
            pw_string(&b, name);
            pw_f32(&b, pct);
            pw_varint(&b, color);
            pw_varint(&b, 0);                         /* BossInfo.Overlay.PROGRESS */
            pw_u8(&b, flags);
            sv_pkt(sp, SP_BOSS_BAR, &b);
        } else {
            if (sp->sent_bosses[k].percent != pct) {
                sp->sent_bosses[k].percent = pct;
                Buf b = {0};
                pw_uuid(&b, sp->sent_bosses[k].uuid);
                pw_varint(&b, 2);                     /* UPDATE_PCT */
                pw_f32(&b, pct);
                sv_pkt(sp, SP_BOSS_BAR, &b);
            }
            if (strcmp(sp->sent_bosses[k].name, name)) {
                snprintf(sp->sent_bosses[k].name, sizeof sp->sent_bosses[k].name, "%s", name);
                Buf b = {0};
                pw_uuid(&b, sp->sent_bosses[k].uuid);
                pw_varint(&b, 3);                     /* UPDATE_NAME */
                pw_string(&b, name);
                sv_pkt(sp, SP_BOSS_BAR, &b);
            }
        }
        seen[k] = 1;
    }
    for (int k = sp->sent_boss_count - 1; k >= 0; k--) {
        if (seen[k]) continue;
        Buf b = {0};
        pw_uuid(&b, sp->sent_bosses[k].uuid);
        pw_varint(&b, 1);                             /* REMOVE */
        sv_pkt(sp, SP_BOSS_BAR, &b);
        sp->sent_bosses[k] = sp->sent_bosses[--sp->sent_boss_count];
        seen[k] = seen[sp->sent_boss_count];
    }
}

/* MinecraftServer.updateTimeLightAndEntities: every twentieth tick each player gets its own world's clock
 * (PlayerList.sendPacketToAllPlayersInDimension), which is how /time set and a night slept through reach the
 * clients - between two of these a client runs its clock on by itself */
void sv_broadcast_time(void) {
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p || !sp->p->e.world) continue;
        sv_send_time(sp, sp->p->e.world);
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
