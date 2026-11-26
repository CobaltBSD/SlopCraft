/* server_play.c - NetHandlerPlayServer: the serverbound play packets.
 *
 * Implemented here: the teleport handshake (CPacketConfirmTeleport / setPlayerLocation), all four movement packets,
 * player digging and PlayerInteractionManager's block breaking, right-clicking a block and using an item,
 * right-clicking an entity (processUseEntity's INTERACT, which is what opens a chest minecart), the window packets
 * of server_window.c (click, close, the transaction handshake, creative slot edits), chat and commands,
 * keep-alive, client settings, the held slot, arm swings, entity actions (sneak / sprint), the ability flags, and
 * the sign editor.
 *
 * Every play packet a 1.12.2 client sends has its handler here.  CPacketUseEntity's
 * ATTACK is implemented: the reach check, the four entity kinds vanilla refuses with a disconnect, a spectator's
 * setSpectatingEntity, and attackTargetEntityWithCurrentItem, which is the same call single player makes from
 * Minecraft.clickMouse.
 *
 * NetHandlerPlayServer.processPlayer is vanilla's: the speed check, player.move(MoverType.PLAYER) from the last
 * good position (block collisions, stepping, footsteps for everybody else), the "moved wrongly" and "into a block"
 * tests that put the player back, the floating counter update() kicks on, and handleFalling. */
#include "server_internal.h"
#include "mods.h"
#include "commands.h"
#include "world.h"
#include "util.h"
#include "gui.h"        /* the command block / structure block handlers (gui_command.c) */
#include "maps.h"       /* book_writable_valid / book_apply_sign */
#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void (*g_mods_net_server_hook)(const char *player, const uint8_t *data, size_t len);   /* mods.h: sc.net */
/* mods.h: a mod's named channel (mods_net.c sets it) */
int (*g_mods_channel_server_hook)(struct ServerPlayer *sp, const char *channel, const uint8_t *data, size_t len);
/* ChatAllowedCharacters.filterAllowedCharacters followed by NetHandlerPlayServer's 30 character limit.  Vanilla
 * works on Java chars; the wire is UTF-8, so this walks code points: anything below U+0020, U+007F and the section
 * sign U+00A7 is dropped, and what is left has to be at most 30 code points.  Returns 0 when it is longer, which
 * is the case where vanilla ignores the payload entirely. */
int sv_filter_item_name(const char *in, char *out, size_t n) {
    size_t w = 0;
    int chars = 0;
    const unsigned char *q = (const unsigned char *)in;
    while (*q) {
        size_t len = *q < 0x80 ? 1 : (*q & 0xE0) == 0xC0 ? 2 : (*q & 0xF0) == 0xE0 ? 3 : (*q & 0xF8) == 0xF0 ? 4 : 1;
        for (size_t i = 1; i < len; i++) if (!q[i]) { len = i ? i : 1; break; }
        unsigned cp;
        switch (len) {
        case 1:  cp = q[0]; break;
        case 2:  cp = (unsigned)(q[0] & 0x1F) << 6 | (unsigned)(q[1] & 0x3F); break;
        case 3:  cp = (unsigned)(q[0] & 0x0F) << 12 | (unsigned)(q[1] & 0x3F) << 6 | (unsigned)(q[2] & 0x3F); break;
        default: cp = (unsigned)(q[0] & 0x07) << 18 | (unsigned)(q[1] & 0x3F) << 12 |
                      (unsigned)(q[2] & 0x3F) << 6 | (unsigned)(q[3] & 0x3F); break;
        }
        if (!(cp < 0x20 || cp == 0x7F || cp == 0xA7)) {
            if (w + len >= n) return 0;
            memcpy(out + w, q, len);
            w += len;
            chars += cp < 0x10000 ? 1 : 2;          /* a Java String counts a supplementary code point twice */
        }
        q += len;
    }
    out[w] = 0;
    return chars <= 30;
}

/* One UTF-8 sequence at q: its code point and length (a truncated or stray byte is one unit of its own value). */
static unsigned sv_utf8_next(const unsigned char *q, size_t *len_out) {
    size_t len = *q < 0x80 ? 1 : (*q & 0xE0) == 0xC0 ? 2 : (*q & 0xF0) == 0xE0 ? 3 : (*q & 0xF8) == 0xF0 ? 4 : 1;
    for (size_t i = 1; i < len; i++) if ((q[i] & 0xC0) != 0x80) { len = 1; break; }
    unsigned cp;
    switch (len) {
    case 1:  cp = q[0]; break;
    case 2:  cp = (unsigned)(q[0] & 0x1F) << 6 | (unsigned)(q[1] & 0x3F); break;
    case 3:  cp = (unsigned)(q[0] & 0x0F) << 12 | (unsigned)(q[1] & 0x3F) << 6 | (unsigned)(q[2] & 0x3F); break;
    default: cp = (unsigned)(q[0] & 0x07) << 18 | (unsigned)(q[1] & 0x3F) << 12 |
                  (unsigned)(q[2] & 0x3F) << 6 | (unsigned)(q[3] & 0x3F); break;
    }
    *len_out = len;
    return cp;
}

/* Java 8's Character.isWhitespace (Unicode 6.2: U+180E is still a space separator; the no-break spaces are not) */
static int sv_java_whitespace(unsigned c) {
    if (c == 0x20 || (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x1F)) return 1;
    return c == 0x1680 || c == 0x180E || (c >= 0x2000 && c <= 0x2006) || (c >= 0x2008 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x205F || c == 0x3000;
}

/* commons-lang3 StringUtils.normalizeSpace (3.5, what 1.12.2 ships) in place: runs of whitespace become one space,
 * U+00A0 becomes a space without counting as whitespace, leading and trailing whitespace go, and then String.trim
 * takes every char <= U+0020 off both ends - so a stray control character at either end disappears rather than
 * getting the player kicked. The result is never longer than the input. */
static void sv_normalize_space(char *s) {
    unsigned char *q = (unsigned char *)s, *w = (unsigned char *)s;
    int start = 1, ws = 0;
    while (*q) {
        size_t len;
        unsigned c = sv_utf8_next(q, &len);
        if (!sv_java_whitespace(c)) {
            start = 0;
            ws = 0;
            if (c == 0xA0) *w++ = ' ';
            else { memmove(w, q, len); w += len; }
        } else {
            if (ws == 0 && !start) *w++ = ' ';
            ws++;
        }
        q += len;
    }
    if (start) { s[0] = 0; return; }
    if (ws > 0) w--;
    *w = 0;
    size_t n = strlen(s), b = 0;
    while (n > 0 && (unsigned char)s[n - 1] <= 0x20) n--;
    while (b < n && (unsigned char)s[b] <= 0x20) b++;
    memmove(s, s + b, n - b);
    s[n - b] = 0;
}

/* ChatAllowedCharacters.isAllowedCharacter over every char of the message: not U+00A7, not below U+0020, not
 * U+007F. Code points, not bytes: 0xA7 is also the second byte of letters such as ç (C3 A7) or Korean syllables. */
static int sv_chat_allowed(const char *s) {
    const unsigned char *q = (const unsigned char *)s;
    while (*q) {
        size_t len;
        unsigned c = sv_utf8_next(q, &len);
        if (c == 0xA7 || c < 0x20 || c == 0x7F) return 0;
        q += len;
    }
    return 1;
}

/* ------------------------------------------------------------------ the MC|... payloads single player used to run locally
 * Single player reaches the integrated server over the pipe like any client, so the handlers that used to run on
 * the client's own world (the command block, command block minecart and structure block editors, books, and
 * picking a block from the main inventory) have to run here, or they do nothing at all. */
static void sv_reply(void *ctx, const char *text) { sv_send_chat_text((ServerPlayer *)ctx, text, CHAT_SYSTEM); }

/* MinecraftServer.isCommandBlockEnabled (an integrated server always is) and EntityPlayer.canUseCommandBlock's
 * canUseCommand(2, "") */
static int sv_command_blocks_ok(ServerPlayer *sp) {
    if (g_server.dedicated && !g_server.command_blocks) { sv_send_chat_json(sp, "{\"translate\":\"advMode.notEnabled\"}", CHAT_SYSTEM); return 0; }
    return 1;
}

static void sv_payload_auto_cmd(ServerPlayer *sp, PRead *r) {
    int x = pr_i32(r), y = pr_i32(r), z = pr_i32(r);
    char *cmd = pr_string_alloc(r, 32767);
    int track = pr_bool(r);
    char mode[16];
    pr_string(r, mode, sizeof mode, 16);
    int conditional = pr_bool(r), automatic = pr_bool(r);
    if (!r->err && sv_command_blocks_ok(sp)) {
        int m = !strcmp(mode, "SEQUENCE") ? 0 : !strcmp(mode, "AUTO") ? 1 : 2;
        World *w = sp->p->e.world;
        command_block_apply(w, sp->p, sp->perm_level >= 2, x, y, z, cmd ? cmd : "", track, m, conditional, automatic, sv_reply, sp);
        sv_chunkmap_block_changed(w, x, y, z);          /* the block and its tile go back to the watchers */
    }
    free(cmd);
}

static void sv_payload_adv_cmd(ServerPlayer *sp, PRead *r) {
    int type = pr_u8(r);
    if (type != 1) return;                             /* 0, the old block form, is gone in 1.12 */
    int eid = pr_i32(r);
    char *cmd = pr_string_alloc(r, 32767);
    int track = pr_bool(r);
    if (!r->err && sv_command_blocks_ok(sp))
        command_minecart_apply(sp->p->e.world, sp->p, sp->perm_level >= 2, eid, cmd ? cmd : "", track, sv_reply, sp);
    free(cmd);
}

static void sv_payload_struct(ServerPlayer *sp, PRead *r) {
    int x = pr_i32(r), y = pr_i32(r), z = pr_i32(r);
    int action = pr_u8(r);
    char mode[16], name[128], mirror[16], rotation[24], metadata[256];
    pr_string(r, mode, sizeof mode, 16);
    pr_string(r, name, sizeof name, 64);
    int pos[3], size[3];
    for (int i = 0; i < 3; i++) pos[i] = pr_i32(r);
    for (int i = 0; i < 3; i++) size[i] = pr_i32(r);
    pr_string(r, mirror, sizeof mirror, 16);
    pr_string(r, rotation, sizeof rotation, 24);
    pr_string(r, metadata, sizeof metadata, 128);
    int ignore = pr_bool(r), air = pr_bool(r), bb = pr_bool(r);
    float integrity = pr_f32(r);
    int64_t seed = pr_varlong(r);
    if (r->err) return;
    World *w = sp->p->e.world;
    structure_block_apply(w, sp->p, sp->perm_level >= 2, x, y, z, action, mode, name, pos, size, mirror, rotation, metadata,
                          ignore, air, bb, integrity, seed, sv_reply, sp);
    sv_chunkmap_block_changed(w, x, y, z);
}

/* MC|BEdit / MC|BSign: the sent stack must be a valid writable book, and so must the one in the main hand */
static void sv_payload_book(ServerPlayer *sp, PRead *r, int sign) {
    ItemStack st = pr_slot(r);
    Player *p = sp->p;
    ItemStack *held = player_held(p);
    enum { WRITABLE_BOOK = 386 };
    if (r->err || stack_empty(&st) || !book_writable_valid(st.tag)) { stack_free(&st); return; }
    if (st.id == WRITABLE_BOOK && !stack_empty(held) && held->id == WRITABLE_BOOK) {
        const Nbt *pages = st.tag ? nbt_get(st.tag, "pages") : NULL;
        int n = pages && pages->type == TAG_LIST ? pages->count : 0;
        const char **text = xcalloc((size_t)(n > 0 ? n : 1), sizeof *text);
        for (int i = 0; i < n; i++) text[i] = pages->children[i]->str ? pages->children[i]->str : "";
        if (sign) book_apply_sign(held, text, n, nbt_string(st.tag, "title", ""), sp->name);
        else book_apply_edit(held, text, n);
        free(text);
    }
    stack_free(&st);
}

/* MC|PickItem: InventoryPlayer.pickItem, then the two slots and the held slot straight back (window -2) */
static void sv_payload_pick_item(ServerPlayer *sp, PRead *r) {
    int slot = pr_varint(r);
    Player *p = sp->p;
    if (r->err || slot < 0 || slot >= INV_MAIN) return;
    player_inventory_pick_item(p, slot);
    int slots[2] = {p->current_item, slot};
    for (int i = 0; i < 2; i++) {
        Buf b = {0};
        pw_u8(&b, 0xFE);                               /* -2: the player's inventory, by inventory index */
        pw_i16(&b, slots[i]);
        pw_slot(&b, &p->main[slots[i]]);
        sv_pkt(sp, SP_SET_SLOT, &b);
    }
    sv_send_held_item(sp);
}

/* ------------------------------------------------------------------ setPlayerLocation */
void sv_set_player_location(ServerPlayer *sp, double x, double y, double z, float yaw, float pitch, int flags) {
    Player *p = sp->p;
    double tx = x + ((flags & 0x01) ? p->e.posX : 0.0);
    double ty = y + ((flags & 0x02) ? p->e.posY : 0.0);
    double tz = z + ((flags & 0x04) ? p->e.posZ : 0.0);
    float ryaw = yaw + ((flags & 0x08) ? p->e.rotationYaw : 0.0f);
    float rpitch = pitch + ((flags & 0x10) ? p->e.rotationPitch : 0.0f);
    sp->has_target = 1;
    sp->target[0] = tx;
    sp->target[1] = ty;
    sp->target[2] = tz;
    if (++sp->teleport_id == 0x7FFFFFFF) sp->teleport_id = 0;
    sp->last_position_update = sp->network_tick_count;
    entity_net_set_position_and_rotation(&p->e, tx, ty, tz, ryaw, rpitch);
    Buf b = {0};
    pw_f64(&b, x);
    pw_f64(&b, y);
    pw_f64(&b, z);
    pw_f32(&b, yaw);
    pw_f32(&b, pitch);
    pw_u8(&b, flags);
    pw_varint(&b, sp->teleport_id);
    sv_pkt(sp, SP_PLAYER_POS_LOOK, &b);
}

/* ------------------------------------------------------------------ movement */
static int move_invalid(double x, double y, double z, float yaw, float pitch) {
    if (!(x == x) || !(y == y) || !(z == z) || !(yaw == yaw) || !(pitch == pitch)) return 1;
    if (isinf(x) || isinf(y) || isinf(z) || isinf(yaw) || isinf(pitch)) return 1;
    return fabs(x) > 3.0e7 || fabs(y) > 3.0e7 || fabs(z) > 3.0e7;
}

static void process_player(ServerPlayer *sp, int has_pos, int has_rot, double x, double y, double z,
                           float yaw, float pitch, int on_ground) {
    Player *p = sp->p;
    /* the client sends getEntityBoundingBox().minY, which for a player is posY */
    if (!has_pos) { x = p->e.posX; y = p->e.posY; z = p->e.posZ; }
    if (!has_rot) { yaw = p->e.rotationYaw; pitch = p->e.rotationPitch; }
    if (move_invalid(x, y, z, yaw, pitch)) {
        sv_disconnect_tr(sp->c, "multiplayer.disconnect.invalid_player_movement");
        return;
    }
    if (sp->queued_end_exit) return;
    if (sp->network_tick_count == 0) {
        sp->first_good[0] = sp->last_good[0] = p->e.posX;
        sp->first_good[1] = sp->last_good[1] = p->e.posY;
        sp->first_good[2] = sp->last_good[2] = p->e.posZ;
    }
    if (sp->has_target) {
        /* the client has not confirmed the last teleport yet: resend it every 20 network ticks */
        if (sp->network_tick_count - sp->last_position_update > 20) {
            sp->last_position_update = sp->network_tick_count;
            sv_set_player_location(sp, sp->target[0], sp->target[1], sp->target[2],
                                   p->e.rotationYaw, p->e.rotationPitch, 0);
        }
        return;
    }
    sp->last_position_update = sp->network_tick_count;
    /* a riding player only turns: the vehicle carries it, and CPacketVehicleMove moves the vehicle */
    if (p->e.riding) {
        entity_net_set_position_and_rotation(&p->e, p->e.posX, p->e.posY, p->e.posZ, yaw, pitch);
        sv_player_update_moving(sp);
        return;
    }
    /* portal.h: a packet whose position is across a portal from the last good one is checked as the move up to the
     * portal on the near side, and carried through it at the end (portal.c; NULL until the first portal set) */
    int portal = g_portal_player_packet_hook ? g_portal_player_packet_hook(sp, &x, &y, &z, &yaw, &pitch) : 0;
    double dx = x - sp->first_good[0], dy = y - sp->first_good[1], dz = z - sp->first_good[2];
    double motion = p->e.motionX * p->e.motionX + p->e.motionY * p->e.motionY + p->e.motionZ * p->e.motionZ;
    double moved = dx * dx + dy * dy + dz * dz;
    if (p->sleeping) {
        if (moved > 1.0) sv_set_player_location(sp, p->e.posX, p->e.posY, p->e.posZ, yaw, pitch, 0);
        return;
    }
    sp->move_packets++;
    int n = sp->move_packets - sp->last_move_packets;
    if (n > 5) n = 1;
    int elytra = entity_is_elytra_flying(&p->e);
    if (!(sp->invulnerable_dimension_change || (gamerule_int(p->e.world, "disableElytraMovementCheck", 0) && elytra))) {
        float limit = elytra ? 300.0f : 100.0f;
        int owner = g_server.owner[0] && !strcmp(g_server.owner, sp->name);   /* isSinglePlayer && getServerOwner */
        if (moved - motion > (double)(limit * (float)n) && !owner) {
            sv_warn("%s moved too quickly! %f,%f,%f", sp->name, dx, dy, dz);
            sv_set_player_location(sp, p->e.posX, p->e.posY, p->e.posZ, p->e.rotationYaw, p->e.rotationPitch, 0);
            return;
        }
    }
    /* player.move(MoverType.PLAYER, ...) from the last good position towards the packet's, then the position is
     * set to the packet's and checked: a client that went further than the collision allows by more than a
     * quarter block ("moved wrongly!") or that ended inside a block it was not inside before is put back. The
     * move is what runs the block collisions (a portal, a cobweb, fire, a cactus), what steps on blocks, and what
     * plays this player's footsteps to everybody else (EntityPlayer.playSound leaves the player out). */
    World *w = p->e.world;
    double old_x = p->e.posX, old_y = p->e.posY, old_z = p->e.posZ, y_before = p->e.posY;
    int was_clear = !world_collides_with_any(w, &p->e, aabb_grow(p->e.bb, -0.0625, -0.0625, -0.0625));
    dx = x - sp->last_good[0];
    dy = y - sp->last_good[1];
    dz = z - sp->last_good[2];
    if (p->e.onGround && !on_ground && dy > 0.0) player_jump(p);
    entity_move(&p->e, 1, dx, dy, dz);
    p->e.onGround = on_ground;
    double moved_y = dy;
    dx = x - p->e.posX;
    dy = y - p->e.posY;
    dy = 0.0;               /* vanilla's "if (d9 > -0.5 || d9 < 0.5) d9 = 0" is always true: no vertical error */
    dz = z - p->e.posZ;
    moved = dx * dx + dy * dy + dz * dz;
    int wrongly = 0;
    if (!sp->invulnerable_dimension_change && moved > 0.0625 && !p->sleeping && !p->is_creative && p->game_type != 3) {
        wrongly = 1;
        sv_warn("%s moved wrongly!", sp->name);
    }
    entity_net_set_position_and_rotation(&p->e, x, y, z, yaw, pitch);
    player_add_movement_exhaustion(p, p->e.posX - old_x, p->e.posY - old_y, p->e.posZ - old_z);   /* addMovementStat */
    if (!p->e.noClip && !p->sleeping) {
        int now_clear = !world_collides_with_any(w, &p->e, aabb_grow(p->e.bb, -0.0625, -0.0625, -0.0625));
        if (was_clear && (wrongly || !now_clear)) {
            sv_set_player_location(sp, old_x, old_y, old_z, yaw, pitch, 0);
            return;
        }
    }
    /* the floating check update() counts: not going down, no flight allowed, no levitation or elytra, and nothing
     * to stand on within the box grown by 1/16 and reaching 0.55 below the feet */
    AABB fb = aabb_grow(p->e.bb, 0.0625, 0.0625, 0.0625);
    fb.minY -= 0.55;
    sp->floating = moved_y >= -0.03125 && !g_server.allow_flight && !p->allow_flying &&
                   entity_potion_amplifier(&p->e, EFF_LEVITATION) < 0 && !elytra && !world_check_block_collision(w, fb);
    p->e.onGround = on_ground;
    sv_player_update_moving(sp);
    entity_handle_falling(&p->e, p->e.posY - y_before, on_ground);
    sp->last_good[0] = p->e.posX;
    sp->last_good[1] = p->e.posY;
    sp->last_good[2] = p->e.posZ;
    if (portal && g_portal_player_moved_hook) g_portal_player_moved_hook(sp, portal);
}

int  (*g_portal_player_packet_hook)(ServerPlayer *sp, double *x, double *y, double *z, float *yaw, float *pitch);
void (*g_portal_player_moved_hook)(ServerPlayer *sp, int portal);

/* ------------------------------------------------------------------ spectating
 * EntityPlayerMP.setSpectatingEntity: a spectator's attack on an entity (processUseEntity ATTACK ->
 * attackTargetEntityWithCurrentItem) makes it the camera (SPacketCamera), and the player follows it until it dies
 * or the player sneaks. NetHandlerPlayServer.handleSpectate (CPacketSpectate, the spectator menu's "Teleport to
 * Player") is something else: it drops any camera and teleports the spectator to the entity, into another of the
 * server's worlds when that is where the entity is. */
void sv_set_spectating(ServerPlayer *sp, Entity *target) {
    Entity *self = &sp->p->e;
    Entity *was = sp->spectating ? sp->spectating : self;
    Entity *now = target ? target : self;
    sp->spectating = now == self ? NULL : now;
    if (was == now) return;
    Buf b = {0};
    pw_varint(&b, now->id);
    sv_pkt(sp, SP_CAMERA, &b);
    sv_set_player_location(sp, now->posX, now->posY, now->posZ, self->rotationYaw, self->rotationPitch, 0);
}

void sv_spectate(ServerPlayer *sp, const uint8_t uuid[16]) {
    if (!sp->p || sp->p->game_type != 3) return;
    int64_t most = 0, least = 0;
    for (int i = 0; i < 8; i++) most = (int64_t)((uint64_t)most << 8 | uuid[i]);
    for (int i = 8; i < 16; i++) least = (int64_t)((uint64_t)least << 8 | uuid[i]);
    /* packetIn.getEntity(world) over MinecraftServer.worlds, in order: the overworld, the Nether, the End (and the
     * mods' dimensions after them) */
    Entity *target = NULL;
    for (int i = 0; i < SV_MAX_WORLDS && !target; i++)
        if (g_server.worlds[i]) target = world_entity_by_uuid(g_server.worlds[i], most, least);
    if (!target) return;
    sv_set_spectating(sp, NULL);
    entity_dismount(&sp->p->e);
    sv_spectate_teleport(sp, target);
}

/* EntityPlayerMP.onUpdateEntity's tail: the camera follows the target, and lets go when it dies or on sneak */
void sv_spectator_tick(ServerPlayer *sp) {
    Entity *t = sp->spectating;
    if (!t || !sp->p) return;
    if (!entity_is_alive(t) || t->isDead) { sv_set_spectating(sp, NULL); return; }
    entity_net_set_position_and_rotation(&sp->p->e, t->posX, t->posY, t->posZ, t->rotationYaw, t->rotationPitch);
    sv_player_update_moving(sp);
    if (entity_is_sneaking(&sp->p->e)) sv_set_spectating(sp, NULL);
}

/* ------------------------------------------------------------------ vehicles
 * NetHandlerPlayServer.processVehicleMove: the client drives the lowest entity it is riding and tells the server
 * where it ended up.  The server checks the same speed limit it checks for a player, applies the position, and
 * answers with SPacketMoveVehicle when it refuses - which is what pulls a desynced boat back.  sv_player_tick
 * captures lowestRiddenEnt / lowestRidden(X1) before every batch of packets, exactly as update() does. */
void sv_send_move_vehicle(ServerPlayer *sp, Entity *e) {
    Buf b = {0};
    pw_f64(&b, e->posX);
    pw_f64(&b, e->posY);
    pw_f64(&b, e->posZ);
    pw_f32(&b, e->rotationYaw);
    pw_f32(&b, e->rotationPitch);
    sv_pkt(sp, SP_MOVE_VEHICLE, &b);
}

void sv_capture_ridden(ServerPlayer *sp) {
    Entity *low = sp->p ? entity_lowest_riding(&sp->p->e) : NULL;
    if (!low || low == &sp->p->e || entity_controlling_passenger(low) != &sp->p->e) {
        sp->lowest_ridden = NULL;
        sp->vehicle_floating = 0;
        sp->vehicle_floating_ticks = 0;
        return;
    }
    sp->lowest_ridden = low;
    sp->lowest_ridden_pos[0] = sp->lowest_ridden_pos1[0] = low->posX;
    sp->lowest_ridden_pos[1] = sp->lowest_ridden_pos1[1] = low->posY;
    sp->lowest_ridden_pos[2] = sp->lowest_ridden_pos1[2] = low->posZ;
}

static void process_vehicle_move(ServerPlayer *sp, PRead *r) {
    double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
    float yaw = pr_f32(r), pitch = pr_f32(r);
    if (r->err) return;
    if (move_invalid(x, y, z, yaw, pitch)) {
        sv_disconnect_tr(sp->c, "multiplayer.disconnect.invalid_vehicle_movement");
        return;
    }
    Player *p = sp->p;
    Entity *e = entity_lowest_riding(&p->e);
    if (!e || e == &p->e || entity_controlling_passenger(e) != &p->e || e != sp->lowest_ridden) return;
    World *w = p->e.world;
    double old_x = e->posX, old_y = e->posY, old_z = e->posZ;
    double dx = x - sp->lowest_ridden_pos[0], dy = y - sp->lowest_ridden_pos[1], dz = z - sp->lowest_ridden_pos[2];
    double moved = dx * dx + dy * dy + dz * dz;
    double motion = e->motionX * e->motionX + e->motionY * e->motionY + e->motionZ * e->motionZ;
    /* vanilla compares the server owner's name with the VEHICLE's getName, so in practice nobody is exempt */
    int owner = g_server.owner[0] && e->custom_name && !strcmp(g_server.owner, e->custom_name);
    if (moved - motion > 100.0 && !owner) {
        sv_warn("%s (vehicle of %s) moved too quickly! %f,%f,%f", entity_type_name(e), sp->name, dx, dy, dz);
        sv_send_move_vehicle(sp, e);
        return;
    }
    /* entity.move(MoverType.PLAYER, ...) from where the vehicle was last put, then the same "moved wrongly" and
     * "into a block" tests as a player's move, which are answered with SPacketMoveVehicle putting it back */
    int was_clear = !world_collides_with_any(w, e, aabb_grow(e->bb, -0.0625, -0.0625, -0.0625));
    dx = x - sp->lowest_ridden_pos1[0];
    dy = y - sp->lowest_ridden_pos1[1] - 1.0e-6;
    dz = z - sp->lowest_ridden_pos1[2];
    entity_move(e, 1, dx, dy, dz);
    double moved_y = dy;
    dx = x - e->posX;
    dy = y - e->posY;
    dy = 0.0;               /* the same always-true test as processPlayer's */
    dz = z - e->posZ;
    int wrongly = 0;
    if (dx * dx + dy * dy + dz * dz > 0.0625) {
        wrongly = 1;
        sv_warn("%s moved wrongly!", entity_type_name(e));
    }
    entity_net_set_position_and_rotation(e, x, y, z, yaw, pitch);
    int now_clear = !world_collides_with_any(w, e, aabb_grow(e->bb, -0.0625, -0.0625, -0.0625));
    if (was_clear && (wrongly || !now_clear)) {
        entity_net_set_position_and_rotation(e, old_x, old_y, old_z, yaw, pitch);
        sv_send_move_vehicle(sp, e);
        return;
    }
    sv_player_update_moving(sp);
    AABB fb = aabb_grow(e->bb, 0.0625, 0.0625, 0.0625);
    fb.minY -= 0.55;
    sp->vehicle_floating = moved_y >= -0.03125 && !g_server.allow_flight && !world_check_block_collision(w, fb);
    sp->lowest_ridden_pos1[0] = e->posX;
    sp->lowest_ridden_pos1[1] = e->posY;
    sp->lowest_ridden_pos1[2] = e->posZ;
}

/* ------------------------------------------------------------------ digging (PlayerInteractionManager)
 * The whole of PlayerInteractionManager's block breaking: onBlockClicked starts it (or harvests at once when the
 * block breaks in one hit or the player is creative), updateBlockRemoving counts curblockDamage every tick and
 * tells everybody else how far it has got (WorldServer.sendBlockBreakProgress -> SPacketBlockBreakAnim, which is
 * what draws the cracks on another player's screen), blockRemoving finishes it when the client says it is done -
 * at 70 % of the work at the least, otherwise the server keeps counting and breaks the block itself once the
 * remaining time has passed (receivedFinishDiggingPacket) - and cancelDestroyingBlock takes the cracks away again.
 * The fields are ServerPlayer's dig_*: digging = isDestroyingBlock, dig_x/y/z = destroyPos, dig_ticks =
 * curblockDamage, dig_start_tick = initialDamage, dig_delayed = receivedFinishDiggingPacket, dig_delayed_x/y/z =
 * delayedDestroyPos, dig_delayed_start = initialBlockDamage, dig_last_progress = durabilityRemainingOnBlock. */

/* MinecraftServer.isBlockProtected: only a dedicated server protects anything (DedicatedServer's override), and
 * only the overworld's spawn square, only when somebody is an op, and never from a player who may send commands */
int sv_is_block_protected(ServerPlayer *sp, World *w, int x, int z) {
    if (!g_server.dedicated || !w || w->dimension != 0) return 0;
    if (g_server.ops.n == 0) return 0;
    if (sv_player_perm(sp) > 0 || g_server.commands_allowed_for_all) return 0;   /* PlayerList.canSendCommands */
    if (g_server.spawn_protection <= 0) return 0;
    int dx = abs(x - w->info.spawn_x), dz = abs(z - w->info.spawn_z);
    return (dx > dz ? dx : dz) <= g_server.spawn_protection;
}

/* World.extinguishFire(player, pos, side): the fire in front of the clicked face goes out */
static int sv_extinguish_fire(World *w, Entity *player, int x, int y, int z, int face) {
    if (face < 0 || face > 5) return 0;
    x += FACE_DX[face]; y += FACE_DY[face]; z += FACE_DZ[face];
    if (BS_ID(world_get_state(w, x, y, z)) != ID_FIRE) return 0;
    world_play_event(w, player, 1009, x, y, z, 0);
    world_set_air(w, x, y, z);
    return 1;
}

/* ------------------------------------------------------------------ DemoPlayerInteractionManager ([gui] sweep)
 * A demo server's players: the welcome screen a second in, the day messages and the three help lines on day one,
 * and from total time 120500 on (five days and a little) no digging, no harvesting and no right-click, with
 * demo.reminder at most every 100 ticks of trying. */
static void sv_demo_reminder(ServerPlayer *sp) {
    if (sp->demo_reminder > 100) {
        sv_send_chat_json(sp, "{\"translate\":\"demo.reminder\"}", CHAT_SYSTEM);
        sp->demo_reminder = 0;
    }
}

static int sv_demo_blocked(ServerPlayer *sp) { return g_server.demo && sp->demo_expired; }

/* DemoPlayerInteractionManager.updateBlockRemoving, after PlayerInteractionManager's (the world's total time is the
 * overworld's: a WorldServerMulti reads it through its DerivedWorldInfo) */
static void sv_demo_tick(ServerPlayer *sp) {
    World *w = g_server.worlds[0] ? g_server.worlds[0] : sp->p->e.world;
    ++sp->demo_ticks;
    int64_t i = w->info.total_time;
    int64_t j = i / 24000 + 1;
    if (!sp->demo_intro_shown && sp->demo_ticks > 20) {
        sp->demo_intro_shown = 1;
        sv_send_game_state(sp, 5, 0.0f);
    }
    sp->demo_expired = i > 120500;
    if (sp->demo_expired) ++sp->demo_reminder;
    if (i % 24000 == 500) {
        if (j <= 6) {
            char json[64];
            snprintf(json, sizeof json, "{\"translate\":\"demo.day.%lld\"}", (long long)j);
            sv_send_chat_json(sp, json, CHAT_SYSTEM);
        }
    } else if (j == 1) {
        if (i == 100) sv_send_game_state(sp, 5, 101.0f);
        else if (i == 175) sv_send_game_state(sp, 5, 102.0f);
        else if (i == 250) sv_send_game_state(sp, 5, 103.0f);
    } else if (j == 5 && i % 24000 == 22000) {
        sv_send_chat_json(sp, "{\"translate\":\"demo.day.warning\"}", CHAT_SYSTEM);
    }
}

/* PlayerInteractionManager.tryHarvestBlock; in creative the player's own client is sent the block's state too */
static int sv_try_harvest(ServerPlayer *sp, int x, int y, int z) {
    if (sv_demo_blocked(sp)) return 0;   /* the demo's tryHarvestBlock */
    Player *p = sp->p;
    const ItemStack *held = player_held(p);
    const Item *it = stack_empty(held) ? NULL : item_by_id(held->id);
    if (p->is_creative && it && it->name && strstr(it->name, "_sword")) return 0;
    int ok = player_destroy_block(p, x, y, z);
    if (p->is_creative) sv_send_block_change(sp, p->e.world, x, y, z);
    return ok;
}

static void sv_on_block_clicked(ServerPlayer *sp, int x, int y, int z, int face) {
    if (sv_demo_blocked(sp)) { sv_demo_reminder(sp); return; }   /* the demo's onBlockClicked */
    Player *p = sp->p;
    World *w = p->e.world;
    /* Forge's onBlockClicked starts with PlayerInteractEvent.LeftClickBlock: cancelled, the client is told the block
     * as it is and nothing happens; its useBlock / useItem DENY skip the block's onBlockClicked / the digging */
    int deny = 0;
    if (!mods_event_block_click(w, &p->e, x, y, z, face, &deny)) { sv_send_block_change(sp, w, x, y, z); return; }
    if (p->is_creative) {
        if (!sv_extinguish_fire(w, NULL, x, y, z, face)) sv_try_harvest(sp, x, y, z);
        return;
    }
    /* hasLimitedInteractions: a spectator does nothing, adventure needs a held item whose CanDestroy names it */
    if (!player_can_destroy_block(&p->e, x, y, z)) return;
    sv_extinguish_fire(w, NULL, x, y, z, face);
    sp->dig_start_tick = sp->dig_ticks;
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    float f = 1.0f;
    if (b->material != &MAT_AIR) {
        if (!(deny & 1)) b->cls->on_clicked(b, w, x, y, z, &p->e);   /* the note block's note, the dragon egg's jump */
        f = player_relative_hardness(p, s, x, y, z);
    }
    if (deny & 2) {
        if (f >= 1.0f) sv_send_block_change(sp, w, x, y, z);
        return;
    }
    if (b->material != &MAT_AIR && f >= 1.0f) {
        sv_try_harvest(sp, x, y, z);
    } else {
        sp->digging = 1;
        sp->dig_x = x; sp->dig_y = y; sp->dig_z = z;
        int n = (int)(f * 10.0f);
        sv_send_block_break_progress(w, p->e.id, x, y, z, n);
        sp->dig_last_progress = n;
    }
}

static void sv_block_removing(ServerPlayer *sp, int x, int y, int z) {
    if (sv_demo_blocked(sp)) return;   /* the demo's blockRemoving */
    if (x != sp->dig_x || y != sp->dig_y || z != sp->dig_z) return;
    Player *p = sp->p;
    World *w = p->e.world;
    int n = sp->dig_ticks - sp->dig_start_tick;
    BState s = world_get_state(w, x, y, z);
    if (bs_block(s)->material == &MAT_AIR) return;
    float f = player_relative_hardness(p, s, x, y, z) * (float)(n + 1);
    if (f >= 0.7f) {
        sp->digging = 0;
        sv_send_block_break_progress(w, p->e.id, x, y, z, -1);
        sv_try_harvest(sp, x, y, z);
    } else if (!sp->dig_delayed) {
        sp->digging = 0;
        sp->dig_delayed = 1;
        sp->dig_delayed_x = x; sp->dig_delayed_y = y; sp->dig_delayed_z = z;
        sp->dig_delayed_start = sp->dig_start_tick;
    }
}

static void sv_cancel_destroying(ServerPlayer *sp) {
    sp->digging = 0;
    sv_send_block_break_progress(sp->p->e.world, sp->p->e.id, sp->dig_x, sp->dig_y, sp->dig_z, -1);
}

/* PlayerInteractionManager.updateBlockRemoving, the first thing EntityPlayerMP.onUpdate does every tick. The
 * hardness of the block being dug is asked at delayedDestroyPos, as vanilla asks it - only its state is the one at
 * destroyPos. */
static void sv_dig_tick_base(ServerPlayer *sp);

void sv_dig_tick(ServerPlayer *sp) {
    sv_dig_tick_base(sp);
    if (g_server.demo && sp->p && sp->p->e.world) sv_demo_tick(sp);
}

static void sv_dig_tick_base(ServerPlayer *sp) {
    Player *p = sp->p;
    if (!p || !p->e.world) return;
    World *w = p->e.world;
    ++sp->dig_ticks;
    if (sp->dig_delayed) {
        int n = sp->dig_ticks - sp->dig_delayed_start;
        BState s = world_get_state(w, sp->dig_delayed_x, sp->dig_delayed_y, sp->dig_delayed_z);
        if (bs_block(s)->material == &MAT_AIR) {
            sp->dig_delayed = 0;
        } else {
            float f = player_relative_hardness(p, s, sp->dig_delayed_x, sp->dig_delayed_y, sp->dig_delayed_z) * (float)(n + 1);
            int k = (int)(f * 10.0f);
            if (k != sp->dig_last_progress) {
                sv_send_block_break_progress(w, p->e.id, sp->dig_delayed_x, sp->dig_delayed_y, sp->dig_delayed_z, k);
                sp->dig_last_progress = k;
            }
            if (f >= 1.0f) {
                sp->dig_delayed = 0;
                sv_try_harvest(sp, sp->dig_delayed_x, sp->dig_delayed_y, sp->dig_delayed_z);
            }
        }
    } else if (sp->digging) {
        BState s = world_get_state(w, sp->dig_x, sp->dig_y, sp->dig_z);
        if (bs_block(s)->material == &MAT_AIR) {
            sv_send_block_break_progress(w, p->e.id, sp->dig_x, sp->dig_y, sp->dig_z, -1);
            sp->dig_last_progress = -1;
            sp->digging = 0;
        } else {
            int n = sp->dig_ticks - sp->dig_start_tick;
            float f = player_relative_hardness(p, s, sp->dig_delayed_x, sp->dig_delayed_y, sp->dig_delayed_z) * (float)(n + 1);
            int k = (int)(f * 10.0f);
            if (k != sp->dig_last_progress) {
                sv_send_block_break_progress(w, p->e.id, sp->dig_x, sp->dig_y, sp->dig_z, k);
                sp->dig_last_progress = k;
            }
        }
    }
}

static void process_digging(ServerPlayer *sp, PRead *r) {
    int action = pr_varint(r);
    int x, y, z;
    pr_position(r, &x, &y, &z);
    int face = pr_u8(r) % 6;                 /* EnumFacing.byIndex(readUnsignedByte()): abs(index % 6) */
    if (r->err) return;
    Player *p = sp->p;
    World *w = p->e.world;
    sv_mark_active(sp);
    switch (action) {
    case DIG_SWAP_HANDS:
        if (p->game_type != 3) {
            ItemStack tmp = p->offhand;
            p->offhand = *player_held(p);
            *player_held(p) = tmp;
        }
        return;
    case DIG_DROP_ITEM:
        if (p->game_type != 3) player_drop_item(p, 0);
        return;
    case DIG_DROP_ALL:
        if (p->game_type != 3) player_drop_item(p, 1);
        return;
    case DIG_RELEASE_USE_ITEM: {
        void player_stop_active_hand(Player *p);   /* item_use.c */
        player_stop_active_hand(p);        /* EntityLivingBase.stopActiveHand: a bow shoots here */
        /* a Forge item's use its Java keeps on the server's player (onPlayerStoppedUsing: Sim.release) */
        if (g_mods_player_release_hook) g_mods_player_release_hook(&p->e);
        return;
    }
    case DIG_START: case DIG_ABORT: case DIG_STOP: {
        double ddx = p->e.posX - (x + 0.5), ddy = p->e.posY - (y + 0.5) + 1.5, ddz = p->e.posZ - (z + 0.5);
        /* Forge's processPlayerDigging: (REACH_DISTANCE + 1) squared - vanilla's 36 for the attribute's 5 [fgmisc] */
        double dist = player_reach_distance(&p->e) + 1.0;
        if (ddx * ddx + ddy * ddy + ddz * ddz > dist * dist) return;
        if (y >= g_server.build_limit) return;
        break;
    }
    default:
        return;
    }
    if (action == DIG_START) {
        /* a protected spawn or a block outside the world border is refused with the block's real state */
        if (!sv_is_block_protected(sp, w, x, z) && wb_contains_block(world_border(w), x, z)) sv_on_block_clicked(sp, x, y, z, face);
        else sv_send_block_change(sp, w, x, y, z);
        return;
    }
    if (action == DIG_STOP) sv_block_removing(sp, x, y, z);
    else sv_cancel_destroying(sp);
    /* vanilla answers STOP and ABORT with the authoritative state whenever the block did not turn to air */
    if (bs_block(world_get_state(w, x, y, z))->material != &MAT_AIR) sv_send_block_change(sp, w, x, y, z);
}

/* ------------------------------------------------------------------ using items */
static void process_use_on_block(ServerPlayer *sp, PRead *r) {
    int x, y, z;
    pr_position(r, &x, &y, &z);
    int face = pr_varint(r);
    int hand = pr_varint(r);
    float hx = pr_f32(r), hy = pr_f32(r), hz = pr_f32(r);
    if (r->err || face < 0 || face > 5 || hand < 0 || hand > 1) return;
    Player *p = sp->p;
    World *w = p->e.world;
    sv_mark_active(sp);
    int limit = g_server.build_limit;
    if (y < limit - 1 || (face != 1 && y < limit)) {
        double dx = p->e.posX - (x + 0.5), dy = p->e.posY - (y + 0.5), dz = p->e.posZ - (z + 0.5);
        /* Forge's processTryUseItemOnBlock: (REACH_DISTANCE + 3) squared - vanilla's 64 for 5 [fgmisc] */
        double dist = player_reach_distance(&p->e) + 3.0;
        if (!sp->has_target && dx * dx + dy * dy + dz * dz < dist * dist && !sv_is_block_protected(sp, w, x, z) &&
            wb_contains_block(world_border(w), x, z)) {
            Vec3d hit = {x + (double)hx, y + (double)hy, z + (double)hz};
            /* PlayerInteractEvent.RightClickBlock: cancelled, nothing happens; its useBlock / useItem DENY skip
             * the block's activation / the item's use (PlayerInteractionManager.processRightClickBlock) */
            int deny = 0;
            if (sv_demo_blocked(sp)) sv_demo_reminder(sp);   /* the demo's processRightClickBlock: PASS */
            else if (mods_event_block_interact_ex(w, &p->e, x, y, z, world_get_state(w, x, y, z), face, &deny))
                player_use_item_on_block_ex(p, x, y, z, (Facing)face, hit, hand, deny);
        }
    } else {
        char lim[16];
        snprintf(lim, sizeof lim, "%d", limit);
        const char *arg = lim;
        char *json = sv_translate_json_color("build.tooHigh", "red", 1, &arg);
        sv_send_chat_json(sp, json, CHAT_GAME_INFO);
        free(json);
    }
    sv_send_block_change(sp, w, x, y, z);
    sv_send_block_change(sp, w, x + FACE_DX[face], y + FACE_DY[face], z + FACE_DZ[face]);
}

/* ------------------------------------------------------------------ CPacketUseEntity
 * NetHandlerPlayServer.processUseEntity: the reach check (36 squared, 9 when the entity cannot be seen), then
 * interactOn / applyPlayerInteraction, which is how a chest minecart's container and a mob's right-click
 * behaviour are reached, or attackTargetEntityWithCurrentItem, which is the same call single player makes from
 * Minecraft.clickMouse. */
static void process_use_entity(ServerPlayer *sp, PRead *r) {
    int eid = pr_varint(r);
    int action = pr_varint(r);
    float hx = 0, hy = 0, hz = 0;
    if (action == 2) { hx = pr_f32(r); hy = pr_f32(r); hz = pr_f32(r); }
    int hand = (action == 0 || action == 2) ? pr_varint(r) : 0;
    if (r->err || hand < 0 || hand > 1) return;
    Player *p = sp->p;
    World *w = p->e.world;
    sv_mark_active(sp);
    Entity *e = world_entity_by_id(w, eid);
    if (!e || e->isDead) return;
    if (action == 1) {
        /* "Player <name> tried to attack an invalid entity": the four kinds vanilla refuses outright, with a
         * disconnect rather than a silent drop - a client that sends one is not a vanilla client */
        if (e == &p->e || e->kind == ENT_ITEM || e->kind == ENT_XP_ORB || e->kind == ENT_ARROW) {
            sv_warn("Player %s tried to attack an invalid entity", sp->name);
            sv_disconnect_tr(sp->c, "multiplayer.disconnect.invalid_entity_attacked");
            return;
        }
    } else if (e == &p->e) {
        return;
    }
    /* the reach: 6 blocks, or 3 when the player's eyes cannot see the entity's (canEntityBeSeen) */
    double dx = p->e.posX - e->posX, dy = p->e.posY - e->posY, dz = p->e.posZ - e->posZ;
    double reach = entity_can_see(&p->e, e) ? 36.0 : 9.0;
    if (dx * dx + dy * dy + dz * dz >= reach) return;
    if (action == 1 && p->game_type == 3) {
        /* EntityPlayerMP.attackTargetEntityWithCurrentItem: a spectator's attack is setSpectatingEntity */
        sv_set_spectating(sp, e);
        return;
    }
    if (action == 1 && e->type && (e->type->flags & ETF_JAVA) && g_mods_entity_attack_hook) {
        /* an entity of a mod's own kind: its attackEntityFrom decides (a boat breaks and drops itself) */
        if (mods_event_attack_entity(p->e.world, &p->e, e)) g_mods_entity_attack_hook(e, &p->e, 1.0f);
        return;
    }
    if (action == 1) {
        /* pvp=false is not refused here: EntityPlayerMP.canAttackPlayer refuses it inside attackEntityFrom, so
         * the swing, the cooldown reset and the weak-attack sound all still happen (scoreboard.c) */
        if (mods_event_attack_entity(p->e.world, &p->e, e))   /* AttackEntityEvent */
            player_attack_entity(p, e);                       /* attackTargetEntityWithCurrentItem */
        return;
    }
    /* INTERACT_AT is Entity.applyPlayerInteraction with the packet's hit vector and nothing else: only
     * EntityArmorStand overrides it (its equipment swap); everything else answers PASS and the client follows a PASS
     * with INTERACT. INTERACT is EntityPlayer.interactOn: processInitialInteract, then the held item's
     * interactWithEntity - which is how a name tag names a stand, the stand's applyPlayerInteraction having passed
     * on it. Running interactOn for both made a spectator hear "container.spectatorCantOpen" twice, opened a cart's
     * window twice, took a lead straight off again and spent two name tags on one stand. */
    if (action == 2) {
        /* ForgeHooks.onInteractEntityAt first: PlayerInteractEvent.EntityInteractSpecific, cancelled is PASS */
        if (!mods_event_entity_interact_at(&p->e, e, hx, hy, hz, hand)) return;
        player_apply_entity_interaction(p, e, (Vec3d){hx, hy, hz}, hand);
        return;
    }
    /* EntityPlayer.interactOn: Forge's EntityInteract first, then a Forge entity's processInitialInteract (riding a
     * mod's boat, its GUI), then the engine's */
    if (p->game_type != 3 && !mods_event_entity_interact(&p->e, e, hand)) return;
    if (e->type && (e->type->flags & ETF_SCRIPTED) && g_mods_entity_interact_hook && g_mods_entity_interact_hook(e, &p->e, hand)) return;
    player_interact_entity_ex(p, e, hand, 0);
}

/* ------------------------------------------------------------------ chat */
static void process_chat(ServerPlayer *sp, PRead *r) {
    char msg[1100];
    pr_string(r, msg, sizeof msg, 256);
    if (r->err) return;
    if (sp->settings.chat_visibility == 2) {
        char *json = sv_translate_json_color("chat.cannotSend", "red", 0, NULL);
        sv_send_chat_json(sp, json, CHAT_SYSTEM);
        free(json);
        return;
    }
    sv_mark_active(sp);
    sv_normalize_space(msg);
    if (!sv_chat_allowed(msg)) {
        sv_disconnect_tr(sp->c, "multiplayer.disconnect.illegal_characters");
        return;
    }
    if (msg[0] == '/') {
        /* CommandHandler.executeCommand with this EntityPlayerMP as the ICommandSender: its own position, world
         * and permission level, and every reply goes back to it as an SPacketChat (commands_execute_remote).
         * Every command goes to the dispatcher, whatever the level: it is each command's checkPermission that
         * refuses (commands.generic.permission), so a player at level 0 still has /tell, /me, /help, /trigger
         * and the mods' commands that ask for no permission. */
        if (g_server.g) {
            sv_log("%s issued server command: %s", sp->name, msg);
            commands_execute_remote(g_server.g, sp, msg);
        }
    } else {
        /* the mods' chat event (Forge's ServerChatEvent): a listener may cancel the message, replace its text, or
         * replace the whole line (ServerChatEvent.setComponent, which ForgeHooks.onServerChatEvent hands back to
         * NetHandlerPlayServer to broadcast). All are no-ops with no mods loaded, and a replaced text is re-checked
         * for the characters vanilla refuses above rather than trusted. */
        char *replaced = NULL, *line = NULL;
        if (!mods_event_chat_ex(sp->name, msg, &replaced, &line)) return;
        if (replaced) {
            if (sv_chat_allowed(replaced)) snprintf(msg, sizeof msg, "%s", replaced);
            free(replaced);
        }
        if (line) {
            /* PlayerList.sendMessage(component, false): the log gets its getUnformattedText */
            char *text = net_text_format_json(line);
            if (text) { net_strip_formatting(text); sv_log("%s", text); free(text); }
            for (int i = 0; i < g_server.player_count; i++) sv_send_chat_json(g_server.players[i], line, CHAT_CHAT);
            free(line);
        } else {
            /* new TextComponentTranslation("chat.type.text", player.getDisplayName(), s) */
            char name[1024];
            sv_player_display_json(&sp->p->e, sp->name, name, sizeof name);
            const char *args[2] = {name, msg};
            char *json = sv_translate_json("chat.type.text", 2, args);
            sv_log("<%s> %s", sp->name, msg);
            for (int i = 0; i < g_server.player_count; i++) sv_send_chat_json(g_server.players[i], json, CHAT_CHAT);
            free(json);
        }
    }
    sp->chat_spam += 20;
    if (sp->chat_spam > 200 && sp->perm_level <= 0) sv_disconnect_tr(sp->c, "disconnect.spam");
}

/* ------------------------------------------------------------------ the PLAY packets sv_handle_play dispatches */
static void process_confirm_teleport(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    int tid = pr_varint(r);
    if (!r->err && sp->has_target && tid == sp->teleport_id) {
        entity_net_set_position_and_rotation(&p->e, sp->target[0], sp->target[1], sp->target[2],
                                             p->e.rotationYaw, p->e.rotationPitch);
        if (sp->invulnerable_dimension_change) {
            sp->last_good[0] = sp->target[0];
            sp->last_good[1] = sp->target[1];
            sp->last_good[2] = sp->target[2];
            sp->invulnerable_dimension_change = 0;
        }
        sp->has_target = 0;
    }
}

static void process_player_ground(ServerPlayer *sp, PRead *r) {
    int og = pr_u8(r) != 0;
    if (!r->err) process_player(sp, 0, 0, 0, 0, 0, 0, 0, og);
}

static void process_player_position(ServerPlayer *sp, PRead *r) {
    double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
    int og = pr_u8(r) != 0;
    if (!r->err) process_player(sp, 1, 0, x, y, z, 0, 0, og);
}

static void process_player_rotation(ServerPlayer *sp, PRead *r) {
    float yaw = pr_f32(r), pitch = pr_f32(r);
    int og = pr_u8(r) != 0;
    if (!r->err) process_player(sp, 0, 1, 0, 0, 0, yaw, pitch, og);
}

static void process_player_position_rotation(ServerPlayer *sp, PRead *r) {
    double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
    float yaw = pr_f32(r), pitch = pr_f32(r);
    int og = pr_u8(r) != 0;
    if (!r->err) process_player(sp, 1, 1, x, y, z, yaw, pitch, og);
}

static void process_try_use_item(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    int hand = pr_varint(r);
    if (r->err || hand < 0 || hand > 1) return;
    sv_mark_active(sp);
    ItemStack *st = hand ? &p->offhand : player_held(p);
    /* PlayerInteractEvent.RightClickItem; a demo past its time answers PASS with a reminder */
    if (!stack_empty(st) && sv_demo_blocked(sp)) sv_demo_reminder(sp);
    else if (!stack_empty(st) && mods_event_item_use(p->e.world, &p->e, st->id, hand)) player_use_item(p, hand);
}

static void process_keep_alive(ServerPlayer *sp, PRead *r) {
    int64_t key = pr_i64(r);
    if (r->err) return;
    if (sp->keepalive_pending && key == sp->keepalive_key) {
        int ms = (int)((int64_t)(net_time() * 1000.0) - sp->keepalive_time);
        sp->ping = (sp->ping * 3 + ms) / 4;
        sp->keepalive_pending = 0;
    } else if (!g_server.owner[0] || strcmp(g_server.owner, sp->name)) {
        /* processKeepAlive: an unexpected key drops anybody but the integrated server's owner */
        sv_disconnect_tr(sp->c, "disconnect.timeout");
    }
}

static void process_client_settings(ServerPlayer *sp, PRead *r) {
    pr_string(r, sp->settings.language, sizeof sp->settings.language, 16);
    sp->settings.view_distance = pr_u8(r);
    sp->settings.chat_visibility = pr_varint(r);
    sp->settings.chat_colors = pr_bool(r);
    sp->settings.skin_parts = pr_u8(r);
    sp->settings.main_hand = pr_varint(r);
}

static void process_held_item_change(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    int slot = pr_i16(r);
    if (r->err) return;
    if (slot < 0 || slot >= 9) { sv_warn("%s tried to set an invalid carried item", sp->name); return; }
    p->current_item = slot;
    sp->last_held_slot = slot;
    sv_mark_active(sp);
}

static void process_animation(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    int hand = pr_varint(r);
    if (r->err) return;
    sv_mark_active(sp);
    /* processAnimation: EntityPlayerMP.swingArm, which is EntityLivingBase.swingArm - not
     * EntityPlayerSP.swingArm, whose last line tells the server what the client just did */
    living_swing_arm(&p->e, hand ? 1 : 0);
    sv_entity_animation(&p->e, hand ? 3 : 0, 0);
}

static void process_entity_action(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    pr_varint(r);                        /* entity id: always the sender's own */
    int action = pr_varint(r);
    int aux = pr_varint(r);              /* auxData (horse jump power) */
    if (r->err) return;
    sv_mark_active(sp);
    switch (action) {
    case EA_START_SNEAKING: p->e.sneaking = 1; break;
    case EA_STOP_SNEAKING:  p->e.sneaking = 0; break;
    case EA_START_SPRINTING: p->e.sprinting = 1; break;
    case EA_STOP_SPRINTING:  p->e.sprinting = 0; break;
    case EA_STOP_SLEEPING:
        if (p->sleeping) {
            player_wake_up_ex(p, 0, 1);   /* wakeUpPlayer(false, true, true) */
            /* wakeUpPlayer moves the player: the client is told where it ended up */
            sp->has_target = 1;
            sp->target[0] = p->e.posX;
            sp->target[1] = p->e.posY;
            sp->target[2] = p->e.posZ;
        }
        break;
    case EA_START_RIDING_JUMP:
        /* IJumpingMount.handleStartJump, which for a horse is setJumpPower */
        if (p->e.riding && aux > 0) horse_set_jump_power(p->e.riding, aux);
        break;
    case EA_STOP_RIDING_JUMP:
        if (p->e.riding) horse_set_jump_power(p->e.riding, -1);
        break;
    case EA_OPEN_INVENTORY:
        /* AbstractHorse.openGUI: the saddle / armour / chest window of the mount being ridden */
        if (p->e.riding) horse_open_inventory(p->e.riding, &p->e);
        break;
    case EA_START_FALL_FLYING:
        /* setElytraFlying when falling through the air (not in water, not already gliding) with a usable
         * elytra on; clearElytraFlying otherwise */
        if (!p->e.onGround && p->e.motionY < 0.0 && !entity_is_elytra_flying(&p->e) && !p->e.inWater) {
            if (elytra_is_usable(&p->armor[2]) && entity_living(&p->e)) entity_living(&p->e)->fall_flying = 1;
        } else if (entity_living(&p->e)) {
            entity_living(&p->e)->fall_flying = 0;
        }
        break;
    default: break;
    }
}

static void process_player_abilities(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    /* CPacketPlayerAbilities: the flags byte, flySpeed, walkSpeed. processPlayerAbilities takes only isFlying
     * from it (and only while allowFlying); the speeds and the other flags are the client's to report, not to set */
    int flags = pr_i8(r);
    pr_f32(r);
    pr_f32(r);
    if (r->err) return;
    p->is_flying = (flags & 2) && p->allow_flying;
}

static void process_creative_inventory_action(ServerPlayer *sp, PRead *r) {
    int slot = pr_i16(r);
    ItemStack st = pr_slot(r);
    if (r->err) { stack_free(&st); return; }
    sv_window_creative(sp, slot, st);
}

static void process_update_sign(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    int x, y, z;
    pr_position(r, &x, &y, &z);
    char lines[4][384 * 4 + 1];   /* CPacketUpdateSign: 384 chars, up to 4 UTF-8 bytes each */
    for (int i = 0; i < 4; i++) pr_string(r, lines[i], sizeof lines[i], 384);
    if (r->err) return;
    Nbt *te = tile_get(p->e.world, x, y, z);
    if (te && !strcmp(nbt_string(te, "id", ""), "minecraft:sign")) {
        /* TileEntitySign.getIsEditable / getPlayer: only the sign this player was given the editor for */
        if (!sp->sign_editing || sp->sign_x != x || sp->sign_y != y || sp->sign_z != z) {
            sv_log("Player %s just tried to change non-editable sign", sp->name);
            return;
        }
        static const char *const KEYS[4] = {"Text1", "Text2", "Text3", "Text4"};
        for (int i = 0; i < 4; i++) {
            Buf b = {0};
            net_strip_formatting(lines[i]);   /* TextFormatting.getTextWithoutFormattingCodes */
            pw_bytes(&b, (const uint8_t *)"{\"text\":", 8);
            sv_json_escape(&b, lines[i]);
            pw_u8(&b, '}');
            pw_u8(&b, 0);
            nbt_set_string(te, KEYS[i], (const char *)b.data);
            buf_free(&b);
        }
        sv_chunkmap_block_changed(p->e.world, x, y, z);
    }
    sp->sign_editing = 0;
}

static void process_close_window(ServerPlayer *sp, PRead *r) {
    pr_u8(r);
    if (!r->err) sv_window_close_packet(sp);
}

static void process_confirm_transaction(ServerPlayer *sp, PRead *r) {
    int window = pr_i8(r);               /* readByte: compared with Container.windowId as it is */
    int action = pr_i16(r);
    int accepted = pr_bool(r);           /* readByte() != 0, which processConfirmTransaction never looks at */
    if (!r->err) sv_window_confirm(sp, window, action, accepted);
}

static void process_custom_payload(ServerPlayer *sp, PRead *r) {
    char channel[64];
    pr_string(r, channel, sizeof channel, 20);
    if (r->err) return;
    if (!strcmp(channel, "SC|net")) {
        /* a mod's message (sc.net): the mod layer reads the rest of the payload */
        if (g_mods_net_server_hook) g_mods_net_server_hook(sp->name, r->data + r->pos, r->len - r->pos);
    } else if (g_mods_channel_server_hook && g_mods_channel_server_hook(sp, channel, r->data + r->pos, r->len - r->pos)) {
        /* a mod's own channel (Forge's NetworkRegistry, sc.net.channel) */
    } else if (!strcmp(channel, "MC|Brand")) {
        char brand[64];
        pr_string(r, brand, sizeof brand, 32);
        if (!r->err) sv_log("%s is using client brand %s", sp->name, brand);
    } else if (!strcmp(channel, "MC|TrSel")) {
        int index = pr_i32(r);
        if (!r->err) sv_window_trade_select(sp, index);
    } else if (!strcmp(channel, "MC|Beacon")) {
        int primary = pr_i32(r), secondary = pr_i32(r);
        if (!r->err) sv_window_beacon(sp, primary, secondary);
    } else if (!strcmp(channel, "MC|AutoCmd")) {
        sv_payload_auto_cmd(sp, r);
    } else if (!strcmp(channel, "MC|AdvCmd")) {
        sv_payload_adv_cmd(sp, r);
    } else if (!strcmp(channel, "MC|Struct")) {
        sv_payload_struct(sp, r);
    } else if (!strcmp(channel, "MC|BEdit") || !strcmp(channel, "MC|BSign")) {
        sv_payload_book(sp, r, channel[4] == 'S');
    } else if (!strcmp(channel, "MC|PickItem")) {
        sv_payload_pick_item(sp, r);
    } else if (!strcmp(channel, "MC|ItemName")) {
        /* the payload may be empty, which updateItemName reads as "" */
        char name[160] = "";
        if (pr_remaining(r) >= 1) pr_string(r, name, sizeof name, 32767);
        if (!r->err) {
            char filtered[160];
            if (sv_filter_item_name(name, filtered, sizeof filtered)) sv_window_item_name(sp, filtered);
        }
    }
    /* every other MC|... channel belongs to a later slice */
}

static void process_client_status(ServerPlayer *sp, PRead *r) {
    int action = pr_varint(r);
    if (r->err) return;
    sv_mark_active(sp);
    if (action == 0) {
        /* PERFORM_RESPAWN. Two callers: the "Respawn" button of GuiGameOver, which is only honoured for a
         * player that really is dead, and the credits screen the End's exit portal put up (queuedEndExit),
         * which recreates the player with its inventory (conqueredEnd). */
        if (sp->queued_end_exit) {
            sp->queued_end_exit = 0;
            sv_respawn(sp, 1);
        } else if (sp->p && (sp->p->dead || sp->p->e.health <= 0.0f)) {
            sv_respawn(sp, 0);
            /* MinecraftServer.isHardcore: the recreated player is a spectator, and spectators stop generating */
            World *ow = sv_world(0);
            if (sp->p && ow && ow->info.hardcore) {
                sv_player_set_game_type(sp, 3);
                if (sp->p->e.world) gamerule_set(sp->p->e.world, "spectatorsGenerateChunks", "false");
            }
        }
    } else if (action == 1) {
        sv_send_statistics(sp);
    }
}

static void process_enchant_item(ServerPlayer *sp, PRead *r) {
    int window = pr_i8(r);
    int button = pr_i8(r);
    if (!r->err) sv_window_enchant(sp, window, button);
}

static void process_place_recipe(ServerPlayer *sp, PRead *r) {
    int window = pr_i8(r);
    int recipe = pr_varint(r);
    int make_all = pr_bool(r);
    if (!r->err) sv_window_place_recipe(sp, window, recipe, make_all);
}

static void process_recipe_info(ServerPlayer *sp, PRead *r) {
    /* CPacketRecipeInfo carries either one shown recipe or the two book settings */
    int purpose = pr_varint(r);
    if (r->err) return;
    if (purpose == 0) {
        int id = pr_i32(r);
        if (!r->err) sv_recipe_info_by_id(sp, id);
    } else {
        int gui_open = pr_bool(r), filtering = pr_bool(r);
        if (!r->err) sv_recipe_info(sp, 0, NULL, gui_open, filtering);
    }
}

static void process_seen_advancements(ServerPlayer *sp, PRead *r) {
    /* Action OPENED_TAB carries the tab id, CLOSED_SCREEN carries nothing (and does nothing) */
    int action = pr_varint(r);
    if (r->err || action != 0) return;
    char tab[128];
    pr_string(r, tab, sizeof tab, 32767);
    if (!r->err) sv_select_advancement_tab(sp, tab);
}

static void process_steer_boat(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    /* EntityBoat.setPaddleState */
    int left = pr_bool(r), right = pr_bool(r);
    if (r->err) return;
    if (p->e.riding && entity_is_type(p->e.riding, "boat")) {
        entity_set_int(p->e.riding, "boat.paddle_left_moving", left);
        entity_set_int(p->e.riding, "boat.paddle_right_moving", right);
    }
}

static void process_input(ServerPlayer *sp, PRead *r) {
    Player *p = sp->p;
    /* EntityPlayerMP.setEntityActionState: only while riding */
    float strafe = pr_f32(r), forward = pr_f32(r);
    int flags = pr_u8(r);
    if (r->err) return;
    if (p->e.riding) {
        if (strafe >= -1.0f && strafe <= 1.0f) p->e.moveStrafing = strafe;
        if (forward >= -1.0f && forward <= 1.0f) p->e.moveForward = forward;
        p->e.isJumping = (flags & 1) != 0;
        p->e.sneaking = (flags & 2) != 0;
    }
}

static void process_spectate(ServerPlayer *sp, PRead *r) {
    uint8_t uuid[16];
    pr_uuid(r, uuid);
    if (!r->err) sv_spectate(sp, uuid);
}

static void process_tab_complete(ServerPlayer *sp, PRead *r) {
    /* NetHandlerPlayServer.processTabComplete: the completions go back as one SPacketTabComplete */
    char text[32768];
    pr_string(r, text, sizeof text, 32767);
    int assume_command = pr_bool(r), has_pos = pr_bool(r);
    int pos[3] = {0, 0, 0};
    if (has_pos) pr_position(r, &pos[0], &pos[1], &pos[2]);
    if (r->err) return;
    static char words[64][64];
    int n = commands_tab_complete_remote(g_server.g, sp, text, assume_command, has_pos ? pos : NULL, words, 64);
    Buf b = {0};
    pw_varint(&b, n);
    for (int i = 0; i < n; i++) pw_string(&b, words[i]);
    sv_pkt(sp, SP_TAB_COMPLETE, &b);
}

/* NetHandlerPlayServer's dispatch: one process_<packet> per packet (above, and the longer ones earlier in the file),
 * each for a player that is there (sp->p). A switch, not a table of function pointers: the handlers are static and
 * inline into it. */
void sv_handle_play(ServerPlayer *sp, int id, PRead *r) {
    if (!sp->p) return;
    switch (id) {
    case CP_CONFIRM_TELEPORT: process_confirm_teleport(sp, r); break;
    case CP_PLAYER: process_player_ground(sp, r); break;
    case CP_PLAYER_POSITION: process_player_position(sp, r); break;
    case CP_PLAYER_ROTATION: process_player_rotation(sp, r); break;
    case CP_PLAYER_POSITION_ROTATION: process_player_position_rotation(sp, r); break;
    case CP_PLAYER_DIGGING: process_digging(sp, r); break;
    case CP_TRY_USE_ITEM_ON_BLOCK: process_use_on_block(sp, r); break;
    case CP_TRY_USE_ITEM: process_try_use_item(sp, r); break;
    case CP_CHAT: process_chat(sp, r); break;
    case CP_KEEP_ALIVE: process_keep_alive(sp, r); break;
    case CP_CLIENT_SETTINGS: process_client_settings(sp, r); break;
    case CP_HELD_ITEM_CHANGE: process_held_item_change(sp, r); break;
    case CP_ANIMATION: process_animation(sp, r); break;
    case CP_ENTITY_ACTION: process_entity_action(sp, r); break;
    case CP_PLAYER_ABILITIES: process_player_abilities(sp, r); break;
    case CP_CREATIVE_INVENTORY_ACTION: process_creative_inventory_action(sp, r); break;
    case CP_UPDATE_SIGN: process_update_sign(sp, r); break;
    case CP_CLOSE_WINDOW: process_close_window(sp, r); break;
    case CP_CLICK_WINDOW: sv_window_click(sp, r); break;
    case CP_CONFIRM_TRANSACTION: process_confirm_transaction(sp, r); break;
    case CP_CUSTOM_PAYLOAD: process_custom_payload(sp, r); break;
    case CP_CLIENT_STATUS: process_client_status(sp, r); break;
    case CP_USE_ENTITY: process_use_entity(sp, r); break;
    case CP_ENCHANT_ITEM: process_enchant_item(sp, r); break;
    case CP_PLACE_RECIPE: process_place_recipe(sp, r); break;
    case CP_RECIPE_INFO: process_recipe_info(sp, r); break;
    case CP_SEEN_ADVANCEMENTS: process_seen_advancements(sp, r); break;
    case CP_VEHICLE_MOVE: process_vehicle_move(sp, r); break;
    case CP_STEER_BOAT: process_steer_boat(sp, r); break;
    case CP_INPUT: process_input(sp, r); break;
    case CP_SPECTATE: process_spectate(sp, r); break;
    case CP_TAB_COMPLETE: process_tab_complete(sp, r); break;
    /* NetHandlerPlayServer.handleResourcePackStatus does nothing with the answer either */
    case CP_RESOURCE_PACK_STATUS:
        break;
    default:
        sv_warn("%s sent an unknown play packet 0x%02X", sp->name, id);
        break;
    }
}
