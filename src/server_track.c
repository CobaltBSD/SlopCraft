/* server_track.c - EntityTracker / EntityTrackerEntry, and the server-side mirror of EntityDataManager.
 *
 * One tracker per server world.  Every entity the world holds that vanilla's EntityTracker.track knows about gets
 * an entry carrying its tracking range, update frequency and sendVelocityUpdates flag (the big switch at the top
 * of EntityTracker.track, reproduced in track_params below), the fixed-point position and packed angles it was
 * last sent at, and the set of players it is currently sent to.  EntityTracker.tick walks the entries in the same
 * order vanilla does: updatePlayerList first (visibility, passengers, movement, metadata), then a second pass that
 * re-tests every other entry against the players who moved far enough this tick.
 *
 * The one piece vanilla gets for free and this does not is EntityDataManager: SlopCraft's entities keep their state
 * in plain C fields, not in a watcher, so there is nothing to ask "which entries are dirty?".  The mirror here
 * builds the whole entry set of an entity from the fields (meta_build below is the exact inverse of
 * entity_net.c's apply_entity / apply_living / apply_mob / apply_object, which is what a 1.12.2 client reads),
 * keeps the last set it sent on the tracker entry, and diffs the two.  An entry whose encoded bytes changed is a
 * dirty DataParameter, so SPacketEntityMetadata carries exactly the entries vanilla's would - without a single
 * line of the entity code having to know that a server exists.  The same trick covers the two other watched
 * things: AttributeMap.getDirtyInstances is a diff of the watched attribute values, and the equipment packets are
 * a diff of the six EntityEquipmentSlot stacks.
 *
 * Entities appear and disappear through World.onEntityAdded / onEntityRemoved, as in vanilla: entity.c calls
 * sv_track_entity_added the moment an entity joins a server's world (EntityTracker.track, which tests it against
 * every player at once) and sv_track_entity_removed the moment it is let go - dead and collected at the end of
 * World.updateEntities, or unloaded with its chunk.
 *
 * Per player: the tracking set of each entry (which players see it) and EntityPlayerMP.entityRemoveQueue, the
 * batch of ids that becomes one SPacketDestroyEntities at the end of the tick.  Everything else is per entity. */
#include "server_internal.h"
#include "mods.h"   /* Forge's PlayerEvent.StartTracking / StopTracking (mods agent) */
#include "world.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* DataSerializers registration order (1.12.2), the same table entity_net.c reads with */
enum { SER_BYTE, SER_VARINT, SER_FLOAT, SER_STRING, SER_TEXT, SER_ITEM, SER_BOOL, SER_ROTATIONS, SER_POS,
       SER_OPT_POS, SER_FACING, SER_OPT_UUID, SER_OPT_BLOCK, SER_NBT };

#define SV_MAX_META 24

typedef struct {
    int index, ser;
    Buf v;                       /* the encoded value, exactly as it goes on the wire */
} MetaEnt;

typedef struct {
    MetaEnt v[SV_MAX_META];
    int n;
} MetaSet;

typedef struct SvTrackEntry {
    Entity *e;
    int id;
    int range, update_freq, send_velocity;
    /* EntityTrackerEntry's encoded state */
    int64_t enc_x, enc_y, enc_z;
    int enc_yaw, enc_pitch, last_head;
    double last_motion[3];
    int update_counter;
    double last_x, last_y, last_z;
    int updated_visibility;
    int player_entities_updated;
    int ticks_since_forced_teleport;
    int riding_entity, on_ground;
    int *passengers, passenger_count;   /* the passenger ids last sent (malloc'd) */
    ServerPlayer **tracking;
    int tracking_count, tracking_cap;
    /* the watcher mirror */
    MetaSet meta;
    int meta_known;
    uint64_t attr_sig[ATTR_COUNT];   /* a hash of the base and modifiers last sent for each watched attribute */
    int attr_known;
    ItemStack equip_last[6];
    int equip_known;
    struct SvTrackEntry *hash_next;
} SvTrackEntry;

typedef struct SvTracker {
    World *w;
    int max_range;                /* PlayerList.getEntityViewDistance: (viewDistance - 1) * 16 */
    SvTrackEntry **entries;
    int entry_count, entry_cap;
    SvTrackEntry **hash;
    int hash_cap;
    int announced[32];            /* lightning bolts already sent as SPacketSpawnGlobalEntity */
    int announced_count;
} SvTracker;
#define SV_MAX_ANNOUNCED 32

/* one per world the server holds (server.h SV_MAX_WORLDS), grown with the world slots */
static SvTracker **g_trackers;
static int g_tracker_cap;
#define SV_MAX_TRACKERS g_tracker_cap

static SvTracker *tracker_of(World *w) {
    for (int i = 0; i < SV_MAX_TRACKERS; i++) if (g_trackers[i] && g_trackers[i]->w == w) return g_trackers[i];
    return NULL;
}

/* ================================================================== the metadata mirror */
/* A set's slots keep their value buffers from one build to the next (meta_add empties a slot's buffer rather than
 * dropping it), so a slot past n may still own one: meta_clear frees every slot's. */
static void meta_clear(MetaSet *m) {
    for (int i = 0; i < SV_MAX_META; i++) if (m->v[i].v.data) buf_free(&m->v[i].v);
    m->n = 0;
}

static Buf *meta_add(MetaSet *m, int index, int ser) {
    if (m->n >= SV_MAX_META) return NULL;
    MetaEnt *e = &m->v[m->n++];
    e->index = index;
    e->ser = ser;
    e->v.len = 0;
    return &e->v;
}

static void mb_byte(MetaSet *m, int i, int v) { Buf *b = meta_add(m, i, SER_BYTE); if (b) pw_u8(b, v & 0xFF); }
static void mb_varint(MetaSet *m, int i, int v) { Buf *b = meta_add(m, i, SER_VARINT); if (b) pw_varint(b, v); }
static void mb_float(MetaSet *m, int i, float v) { Buf *b = meta_add(m, i, SER_FLOAT); if (b) pw_f32(b, v); }
static void mb_string(MetaSet *m, int i, const char *s) { Buf *b = meta_add(m, i, SER_STRING); if (b) pw_string(b, s ? s : ""); }
static void mb_bool(MetaSet *m, int i, int v) { Buf *b = meta_add(m, i, SER_BOOL); if (b) pw_bool(b, v); }
static void mb_item(MetaSet *m, int i, const ItemStack *s) { Buf *b = meta_add(m, i, SER_ITEM); if (b) pw_slot(b, s); }
static void mb_facing(MetaSet *m, int i, int v) { Buf *b = meta_add(m, i, SER_FACING); if (b) pw_varint(b, v); }
/* DataSerializers.COMPOUND_TAG: writeCompoundTag; a free shoulder is an empty NBTTagCompound (0A 00 00 00) */
static void mb_nbt(MetaSet *m, int i, const Nbt *c) {
    Buf *b = meta_add(m, i, SER_NBT);
    if (!b) return;
    if (c) { pw_nbt(b, c); return; }
    static const uint8_t EMPTY[4] = {10, 0, 0, 0};
    pw_bytes(b, EMPTY, sizeof EMPTY);
}

static void mb_rotations(MetaSet *m, int i, float x, float y, float z) {
    Buf *b = meta_add(m, i, SER_ROTATIONS);
    if (!b) return;
    pw_f32(b, x); pw_f32(b, y); pw_f32(b, z);
}

/* DataSerializers.OPTIONAL_BLOCK_STATE: a varint, 0 = absent, else Block.getStateId + 1 is NOT used - vanilla
 * writes the raw state id and treats 0 as "no block" (BlockStateBase air) */
static void mb_opt_block(MetaSet *m, int i, int state_id) { Buf *b = meta_add(m, i, SER_OPT_BLOCK); if (b) pw_varint(b, state_id); }

static void mb_opt_uuid(MetaSet *m, int i, int present, int64_t most, int64_t least) {
    Buf *b = meta_add(m, i, SER_OPT_UUID);
    if (!b) return;
    pw_bool(b, present);
    if (!present) return;
    uint8_t u[16];
    uuid_to_bytes(most, least, u);
    pw_uuid(b, u);
}

/* the renderer's state key (id << 4 | meta) as Block.getStateId (id | meta << 12); 0 stays 0 */
static int state_id_from_key(int key) { return key ? ((key >> 4) & 4095) | ((key & 15) << 12) : 0; }

static const char *short_name(const Entity *e) {
    const char *base = entity_type_base_name(e->type);
    if (base) return base;   /* a mod type is tracked as its base */
    const char *n = entity_type_name(e);
    return !strncmp(n, "minecraft:", 10) ? n + 10 : n;
}
#define IS(n, s) (!strcmp((n), (s)))

/* Entity: 0 flags, 1 air, 2 custom name, 3 custom name visible, 4 silent, 5 no gravity */
static void meta_entity(MetaSet *m, const Entity *e) {
    int f = 0;
    if (e->fire > 0) f |= 0x01;
    if (e->sneaking) f |= 0x02;
    if (e->sprinting) f |= 0x08;
    if (e->invisible) f |= 0x20;
    if (e->glowing) f |= 0x40;
    if (e->lv && e->lv->fall_flying) f |= 0x80;
    mb_byte(m, 0, f);
    mb_varint(m, 1, e->air);
    mb_string(m, 2, e->custom_name ? e->custom_name : "");
    mb_bool(m, 3, e->custom_name_visible);
    mb_bool(m, 4, e->silent);
    mb_bool(m, 5, e->no_gravity);
}

/* EntityLivingBase: 6 hand states, 7 health, 8 potion colour, 9 potion ambient, 10 arrows in entity */
static void meta_living_base(MetaSet *m, const Entity *e) {
    const Living *lv = e->lv;
    int hs = 0;
    /* [items] a mob's HAND_STATES is its flag as setActiveHand / resetActiveHand left it (a use with no duration
     * stays active); a player's activeHand is the Player's own (item_use.c), not the Living fields the mobs use */
    int hand = lv->active_hand, in_use = 1;
    if (e->kind == ENT_PLAYER && e->player) { hand = e->player->using_hand - 1; in_use = e->player->item_in_use_count; }
    if (hand >= 0 && in_use > 0) { hs |= 1; if (hand == 1) hs |= 2; }
    mb_byte(m, 6, hs);
    mb_float(m, 7, e->health);
    mb_varint(m, 8, lv->potion_color);
    mb_bool(m, 9, lv->potion_ambient);
    mb_varint(m, 10, lv->arrow_count);
}

static void meta_ageable(MetaSet *m, const Entity *e, const char *n) {
    const Living *lv = e->lv;
    mb_bool(m, 12, lv->growing_age < 0);
    int horse = IS(n, "horse");
    int chest_horse = IS(n, "donkey") || IS(n, "mule") || IS(n, "llama");
    if (horse || chest_horse || IS(n, "zombie_horse") || IS(n, "skeleton_horse")) {
        mb_byte(m, 13, entity_get_int(e, "horse.status", 0));
        mb_opt_uuid(m, 14, lv->has_owner, lv->owner_most, lv->owner_least);
        if (horse) {
            mb_varint(m, 15, entity_get_int(e, "horse.variant", 0));
            mb_varint(m, 16, entity_get_int(e, "horse.armor", 0));
        } else if (chest_horse) {
            mb_bool(m, 15, entity_get_int(e, "horse.chest", 0));
            if (IS(n, "llama")) {
                mb_varint(m, 16, entity_get_int(e, "llama.strength", 0));
                mb_varint(m, 17, entity_get_int(e, "llama.carpet", -1));
                mb_varint(m, 18, entity_get_int(e, "llama.variant", 0));
            }
        }
        return;
    }
    if (IS(n, "pig")) {
        mb_bool(m, 13, entity_get_int(e, "pig.saddled", 0));
        mb_varint(m, 14, entity_get_int(e, "pig.total_boost_time", 0));
        return;
    }
    if (IS(n, "rabbit")) { mb_varint(m, 13, entity_get_int(e, "rabbit.type", 0)); return; }
    if (IS(n, "polar_bear")) { mb_bool(m, 13, entity_get_int(e, "polar_bear.standing", 0)); return; }
    if (IS(n, "sheep")) {
        mb_byte(m, 13, (entity_get_int(e, "sheep.color", 0) & 15) | (entity_get_int(e, "sheep.sheared", 0) ? 16 : 0));
        return;
    }
    if (IS(n, "villager")) { mb_varint(m, 13, entity_get_int(e, "villager.profession", 0)); return; }
    if (IS(n, "wolf") || IS(n, "ocelot") || IS(n, "parrot")) {
        int f = (lv->sitting ? 1 : 0) | (entity_get_int(e, "wolf.angry", 0) ? 2 : 0) | (lv->tamed ? 4 : 0);
        mb_byte(m, 13, f);
        mb_opt_uuid(m, 14, lv->has_owner, lv->owner_most, lv->owner_least);
        if (IS(n, "ocelot")) mb_varint(m, 15, entity_get_int(e, "cat.type", 0));
        else if (IS(n, "parrot")) mb_varint(m, 15, entity_get_int(e, "parrot.variant", 0));
        else {
            mb_float(m, 15, e->health);
            mb_bool(m, 16, entity_get_int(e, "wolf.begging", 0));
            mb_varint(m, 17, 15 - (entity_get_int(e, "wolf.collar", 14) & 15));   /* EnumDyeColor -> dye damage */
        }
    }
}

/* EntityLiving subclasses (index >= 12) */
static void meta_mob(MetaSet *m, const Entity *e) {
    const char *n = short_name(e);
    if (e->type && (e->type->flags & ETF_AGEABLE)) { meta_ageable(m, e, n); return; }
    if (IS(n, "bat")) { mb_byte(m, 12, entity_get_int(e, "bat.hanging", 0) ? 1 : 0); return; }
    if (IS(n, "villager_golem")) { mb_byte(m, 12, entity_get_int(e, "iron_golem.player_created", 0) ? 1 : 0); return; }
    if (IS(n, "snowman")) { mb_byte(m, 12, entity_get_int(e, "snowman.pumpkin", 1) ? 0x10 : 0); return; }
    if (IS(n, "shulker")) {
        mb_facing(m, 12, entity_get_int(e, "shulker.attach_face", 0));
        {   /* ATTACHED_BLOCK_POS, Optional<BlockPos>: absent until the first tick (audit: never sent, so a vanilla
             * client kept a teleported shulker at its old spot) [mobs agent] */
            Buf *b = meta_add(m, 13, SER_OPT_POS);
            int has = entity_get_int(e, "shulker.has_pos", 0);
            if (b) {
                pw_bool(b, has);
                if (has) pw_position(b, entity_get_int(e, "shulker.ax", 0), entity_get_int(e, "shulker.ay", 0), entity_get_int(e, "shulker.az", 0));
            }
        }
        mb_byte(m, 14, entity_get_int(e, "shulker.peek_tick", 0));   /* PEEK_TICK, not the eased peekAmount */
        mb_byte(m, 15, entity_get_int(e, "shulker.color", 16));
        return;
    }
    if (IS(n, "blaze")) { mb_byte(m, 12, entity_get_int(e, "blaze.on_fire", 0) ? 1 : 0); return; }
    if (IS(n, "creeper")) {
        mb_varint(m, 12, entity_get_int(e, "creeper.state", -1));
        mb_bool(m, 13, entity_get_int(e, "creeper.powered", 0));
        mb_bool(m, 14, entity_get_int(e, "creeper.ignited", 0));
        return;
    }
    if (IS(n, "guardian") || IS(n, "elder_guardian")) {
        mb_bool(m, 12, entity_get_int(e, "guardian.moving", 0));
        mb_varint(m, 13, entity_get_int(e, "guardian.target_id", 0));
        return;
    }
    if (IS(n, "evocation_illager") || IS(n, "vindication_illager") || IS(n, "illusion_illager")) {
        mb_byte(m, 12, entity_get_int(e, "illager.aggressive", 0) ? 1 : 0);
        if (!IS(n, "vindication_illager")) mb_byte(m, 13, entity_get_int(e, "evoker.spell", 0));
        return;
    }
    if (IS(n, "skeleton") || IS(n, "stray") || IS(n, "wither_skeleton")) { mb_bool(m, 12, e->lv->swinging_arms); return; }
    if (IS(n, "spider") || IS(n, "cave_spider")) { mb_byte(m, 12, entity_get_int(e, "spider.climbing", 0) ? 1 : 0); return; }
    if (IS(n, "witch")) { mb_bool(m, 12, entity_get_int(e, "witch.drinking", 0)); return; }
    if (IS(n, "zombie") || IS(n, "husk") || IS(n, "zombie_villager") || IS(n, "zombie_pigman")) {
        mb_bool(m, 12, entity_get_int(e, "zombie.child", 0));
        mb_varint(m, 13, 0);                                     /* EntityZombie VILLAGER_TYPE, unused in 1.12 */
        mb_bool(m, 14, entity_get_int(e, "zombie.arms_raised", 0));
        if (IS(n, "zombie_villager")) {
            mb_bool(m, 15, entity_get_int(e, "zombie.converting", 0));
            mb_varint(m, 16, entity_get_int(e, "zombie.villager_profession", 0));
        }
        return;
    }
    if (IS(n, "enderman")) {
        mb_opt_block(m, 12, state_id_from_key(entity_get_int(e, "enderman.carried_state", 0)));
        mb_bool(m, 13, entity_get_int(e, "enderman.screaming", 0));
        return;
    }
    if (IS(n, "ender_dragon")) { mb_varint(m, 12, entity_get_int(e, "dragon.phase", 0)); return; }
    if (IS(n, "wither")) {
        for (int i = 0; i < 3; i++) {
            char key[20];
            snprintf(key, sizeof key, "wither.target%d", i);
            mb_varint(m, 12 + i, entity_get_int(e, key, 0));
        }
        mb_varint(m, 15, entity_get_int(e, "wither.invulnerable", 0));
        return;
    }
    if (IS(n, "ghast")) { mb_bool(m, 12, entity_get_int(e, "ghast.attacking", 0)); return; }
    if (IS(n, "slime") || IS(n, "magma_cube")) { mb_varint(m, 12, entity_get_int(e, "slime.size", 1)); return; }
    if (IS(n, "vex")) { mb_byte(m, 12, entity_get_int(e, "vex.charging", 0) ? 1 : 0); return; }
}

static void meta_living(MetaSet *m, const Entity *e) {
    meta_living_base(m, e);
    const Living *lv = e->lv;
    if (e->kind == ENT_PLAYER) {
        /* EntityPlayer: 11 absorption, 12 score, 13 skin parts, 14 main hand, 15 / 16 shoulder entities */
        const ServerPlayer *sp = sv_player_of(e);
        mb_float(m, 11, lv->absorption_amount);
        mb_varint(m, 12, e->player ? e->player->score : 0);
        mb_byte(m, 13, sp ? sp->settings.skin_parts : 0);   /* PLAYER_MODEL_FLAG registers (byte)0 */
        mb_byte(m, 14, sp ? (sp->settings.main_hand ? 1 : 0) : 1);
        mb_nbt(m, 15, lv->shoulder[0]);
        mb_nbt(m, 16, lv->shoulder[1]);
        return;
    }
    const char *n = short_name(e);
    if (IS(n, "armor_stand")) {
        static const char *const PARTS[6] = {"head", "body", "left_arm", "right_arm", "left_leg", "right_leg"};
        int f = (entity_get_int(e, "armor_stand.small", 0) ? 1 : 0) | (entity_get_int(e, "armor_stand.show_arms", 0) ? 4 : 0) |
                (entity_get_int(e, "armor_stand.no_baseplate", 0) ? 8 : 0) | (entity_get_int(e, "armor_stand.marker", 0) ? 16 : 0);
        mb_byte(m, 11, f);
        for (int i = 0; i < 6; i++) {
            char key[48];
            float v[3];
            for (int a = 0; a < 3; a++) {
                snprintf(key, sizeof key, "armor_stand.%s.%c", PARTS[i], "xyz"[a]);
                v[a] = entity_get_float(e, key, 0.0f);
            }
            mb_rotations(m, 12 + i, v[0], v[1], v[2]);
        }
        return;
    }
    if (!lv->is_mob) return;
    mb_byte(m, 11, (lv->no_ai ? 1 : 0) | (lv->left_handed ? 2 : 0));
    meta_mob(m, e);
}

/* non-living entities */
static void meta_object(MetaSet *m, const Entity *e) {
    const char *n = short_name(e);
    if (e->kind == ENT_ITEM) { mb_item(m, 6, &e->item); return; }
    if (e->kind == ENT_ARROW) {
        mb_byte(m, 6, entity_get_int(e, "arrow.critical", 0) ? 1 : 0);
        if (IS(n, "arrow")) mb_varint(m, 7, entity_get_int(e, "arrow.color", -1));
        return;
    }
    if (e->kind == ENT_TNT) { mb_varint(m, 6, e->fuse); return; }
    if (IS(n, "potion")) { mb_item(m, 6, entity_display_item(e)); return; }
    /* EntityFishHook.DATA_HOOKED_ENTITY: the caught entity's id + 1, 0 for none */
    if (IS(n, "fishing_bobber")) { int c = entity_get_int(e, "fishing_hook.caught_id", 0); mb_varint(m, 6, c > 0 ? c + 1 : 0); return; }
    if (IS(n, "wither_skull")) { mb_bool(m, 6, entity_get_int(e, "wither_skull.invulnerable", 0)); return; }
    if (IS(n, "fireworks_rocket")) {
        mb_item(m, 6, entity_display_item(e));
        mb_varint(m, 7, entity_get_int(e, "firework.boosted_id", 0));
        return;
    }
    if (IS(n, "item_frame")) {
        mb_item(m, 6, entity_display_item(e));
        mb_varint(m, 7, entity_get_int(e, "item_frame.rotation", 0));
        return;
    }
    if (IS(n, "ender_crystal")) {
        mb_bool(m, 7, entity_get_int(e, "end_crystal.show_bottom", 1));
        return;
    }
    if (IS(n, "area_effect_cloud")) {
        /* EntityAreaEffectCloud: RADIUS, COLOR, IGNORE_RADIUS, PARTICLE, PARTICLE_PARAM_1 / 2 - every client draws the
         * cloud's particles itself from these */
        mb_float(m, 6, entity_get_float(e, "cloud.radius", 0.5f));
        mb_varint(m, 7, entity_get_int(e, "cloud.color", 0));
        mb_bool(m, 8, entity_get_int(e, "cloud.waiting", 0));
        mb_varint(m, 9, entity_get_int(e, "cloud.particle", PT_SPELL_MOB));
        mb_varint(m, 10, entity_get_int(e, "cloud.particle_p1", 0));
        mb_varint(m, 11, entity_get_int(e, "cloud.particle_p2", 0));
        return;
    }
    if (IS(n, "boat")) {
        mb_varint(m, 6, entity_get_int(e, "boat.time_since_hit", 0));
        mb_varint(m, 7, entity_get_int(e, "boat.forward_direction", 1));
        mb_float(m, 8, entity_get_float(e, "boat.damage", 0.0f));
        mb_varint(m, 9, entity_get_int(e, "boat.type", 0));
        mb_bool(m, 10, entity_get_int(e, "boat.paddle_left_moving", 0));
        mb_bool(m, 11, entity_get_int(e, "boat.paddle_right_moving", 0));
        return;
    }
    if (e->kind == ENT_VEHICLE) {
        mb_varint(m, 6, entity_get_int(e, "minecart.rolling_amplitude", 0));
        mb_varint(m, 7, entity_get_int(e, "minecart.rolling_direction", 1));
        mb_float(m, 8, entity_get_float(e, "minecart.damage", 0.0f));
        mb_varint(m, 9, state_id_from_key(entity_get_int(e, "minecart.display_state", 0)));
        mb_varint(m, 10, entity_get_int(e, "minecart.display_offset", 6));
        mb_bool(m, 11, entity_get_int(e, "minecart.custom_display", 0));
        if (IS(n, "furnace_minecart")) mb_bool(m, 12, entity_get_int(e, "minecart.powered", 0));
        return;
    }
}

static void meta_build(MetaSet *m, const Entity *e) {
    m->n = 0;   /* the slots' buffers are refilled, not freed */
    if (!e) return;
    meta_entity(m, e);
    if (e->lv) meta_living(m, e);
    else if (e->type && !(e->type->flags & ETF_UNKNOWN)) meta_object(m, e);
}

static int meta_same(const MetaEnt *a, const MetaEnt *b) {
    return a->index == b->index && a->ser == b->ser && a->v.len == b->v.len &&
           (a->v.len == 0 || !memcmp(a->v.data, b->v.data, a->v.len));
}

static void meta_write_entry(Buf *b, const MetaEnt *e) {
    pw_u8(b, e->index);
    pw_varint(b, e->ser);
    pw_bytes(b, e->v.data, e->v.len);
}

/* the last MetaSet an entity was sent with, for the dirty diff; NULL when it is not tracked */
static MetaSet *meta_snapshot_of(const Entity *e);

void sv_write_metadata(Buf *b, Entity *e, int all) {
    MetaSet cur;
    memset(&cur, 0, sizeof cur);
    meta_build(&cur, e);
    const MetaSet *old = all ? NULL : meta_snapshot_of(e);
    for (int i = 0; i < cur.n; i++) {
        if (old) {
            int found = 0;
            for (int j = 0; j < old->n; j++)
                if (old->v[j].index == cur.v[i].index) { found = meta_same(&old->v[j], &cur.v[i]); break; }
            if (found) continue;
        }
        meta_write_entry(b, &cur.v[i]);
    }
    pw_u8(b, 0xFF);
    meta_clear(&cur);
}

/* ================================================================== EntityTracker.track's per-class table
 * The first matching branch of the big if / else chain, as range, update frequency and sendVelocityUpdates.
 * Returns 0 for an entity vanilla does not track at all (lightning, and anything unknown). */
static int track_params(const Entity *e, int *range, int *freq, int *velocity) {
    *velocity = 0;
    if (e->kind == ENT_PLAYER) { *range = 512; *freq = 2; return 1; }
    if (!e->type || (e->type->flags & ETF_UNKNOWN)) return 0;
    /* [luaevents] EntityRegistry.tryTrackingEntity, first: a mod type's registered numbers (a Lua mob's tracking =
     * {...} too); the hook answers 0 for a type that has none */
    if (e->type->legacy_id >= 300 && !(e->type->flags & ETF_JAVA) && g_mods_entity_tracking_hook &&
        g_mods_entity_tracking_hook(e->type, range, freq, velocity)) return 1;
    if (e->type->flags & ETF_JAVA) {
        /* EntityRegistry.registerModEntity's numbers (EntityTracker.track's Forge branch) */
        if (g_mods_entity_tracking_hook && g_mods_entity_tracking_hook(e->type, range, freq, velocity)) return 1;
        *range = 64; *freq = 10; *velocity = 1;
        return 1;
    }
    const char *n = short_name(e);
    static const struct { const char *n; int r, f, v; } T[] = {
        {"fishing_bobber", 64, 5, 1},   {"spectral_arrow", 64, 20, 0}, {"arrow", 64, 20, 0},
        {"small_fireball", 64, 10, 0},  {"dragon_fireball", 64, 10, 1}, {"wither_skull", 64, 10, 1},
        {"fireball", 64, 10, 1},        {"snowball", 64, 10, 1},        {"llama_spit", 64, 10, 0},
        {"ender_pearl", 64, 10, 1},     {"eye_of_ender_signal", 64, 4, 1}, {"egg", 64, 10, 1},
        {"potion", 64, 10, 1},          {"xp_bottle", 64, 10, 1},       {"fireworks_rocket", 64, 10, 1},
        {"item", 64, 20, 1},            {"minecart", 80, 3, 1},         {"chest_minecart", 80, 3, 1},
        {"furnace_minecart", 80, 3, 1}, {"tnt_minecart", 80, 3, 1},     {"hopper_minecart", 80, 3, 1},
        {"spawner_minecart", 80, 3, 1}, {"commandblock_minecart", 80, 3, 1}, {"boat", 80, 3, 1},
        {"squid", 64, 3, 1},            {"wither", 80, 3, 0},           {"shulker_bullet", 80, 3, 1},
        {"bat", 80, 3, 0},              {"ender_dragon", 160, 3, 1},    {"tnt", 160, 10, 1},
        {"falling_block", 160, 20, 1},  {"painting", 160, 0x7FFFFFFF, 0}, {"item_frame", 160, 0x7FFFFFFF, 0},
        {"leash_knot", 160, 0x7FFFFFFF, 0}, {"armor_stand", 160, 3, 1}, {"xp_orb", 160, 20, 1},
        {"area_effect_cloud", 160, 0x7FFFFFFF, 1}, {"ender_crystal", 256, 0x7FFFFFFF, 0},
        {"evocation_fangs", 160, 2, 0},
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        if (IS(n, T[i].n)) { *range = T[i].r; *freq = T[i].f; *velocity = T[i].v; return 1; }
    /* IAnimals: every remaining mob (EntityLiving is IAnimals through IMob / INpc / EntityAnimal) */
    if (e->type->flags & ETF_LIVING) { *range = 80; *freq = 3; *velocity = 1; return 1; }
    return 0;
}

/* ================================================================== entry bookkeeping */
static unsigned id_hash(int id) { unsigned h = (unsigned)id * 0x9E3779B1u; return h ^ (h >> 15); }

static SvTrackEntry *entry_by_id(SvTracker *t, int id) {
    if (!t->hash_cap) return NULL;
    for (SvTrackEntry *e = t->hash[id_hash(id) & (unsigned)(t->hash_cap - 1)]; e; e = e->hash_next)
        if (e->id == id) return e;
    return NULL;
}

static void entry_hash_insert(SvTracker *t, SvTrackEntry *e) {
    if (t->entry_count * 2 >= t->hash_cap) {
        int cap = t->hash_cap ? t->hash_cap * 2 : 256;
        SvTrackEntry **h = xcalloc((size_t)cap, sizeof *h);
        for (int i = 0; i < t->hash_cap; i++)
            for (SvTrackEntry *p = t->hash[i], *nx; p; p = nx) {
                nx = p->hash_next;
                unsigned b = id_hash(p->id) & (unsigned)(cap - 1);
                p->hash_next = h[b];
                h[b] = p;
            }
        free(t->hash);
        t->hash = h;
        t->hash_cap = cap;
    }
    unsigned b = id_hash(e->id) & (unsigned)(t->hash_cap - 1);
    e->hash_next = t->hash[b];
    t->hash[b] = e;
}

static void entry_hash_remove(SvTracker *t, SvTrackEntry *e) {
    if (!t->hash_cap) return;
    unsigned b = id_hash(e->id) & (unsigned)(t->hash_cap - 1);
    for (SvTrackEntry **p = &t->hash[b]; *p; p = &(*p)->hash_next)
        if (*p == e) { *p = e->hash_next; return; }
}

static MetaSet *meta_snapshot_of(const Entity *e) {
    if (!e || !e->world) return NULL;
    SvTracker *t = tracker_of(e->world);
    SvTrackEntry *en = t ? entry_by_id(t, e->id) : NULL;
    return en && en->meta_known ? &en->meta : NULL;
}

static int tracking_has(const SvTrackEntry *en, const ServerPlayer *sp) {
    for (int i = 0; i < en->tracking_count; i++) if (en->tracking[i] == sp) return 1;
    return 0;
}

/* Entity.addTrackingPlayer / removeTrackingPlayer, which EntityTrackerEntry calls as a player starts and stops
 * seeing an entity (a mod boss adds the player to its boss bar there); NULL without the mods' layer */
void (*g_sv_track_changed_hook)(Entity *e, Entity *player, int added);

static void tracking_add(SvTrackEntry *en, ServerPlayer *sp) {
    if (en->tracking_count == en->tracking_cap) {
        en->tracking_cap = en->tracking_cap ? en->tracking_cap * 2 : 8;
        en->tracking = xrealloc(en->tracking, (size_t)en->tracking_cap * sizeof *en->tracking);
    }
    en->tracking[en->tracking_count++] = sp;
    if (g_sv_track_changed_hook && sp->p) g_sv_track_changed_hook(en->e, &sp->p->e, 1);
}

static int tracking_remove(SvTrackEntry *en, ServerPlayer *sp) {
    for (int i = 0; i < en->tracking_count; i++)
        if (en->tracking[i] == sp) {
            memmove(en->tracking + i, en->tracking + i + 1, sizeof *en->tracking * (size_t)(en->tracking_count - i - 1));
            en->tracking_count--;
            if (g_sv_track_changed_hook && sp->p) g_sv_track_changed_hook(en->e, &sp->p->e, 0);
            if (sp->p) mods_event_tracking(&sp->p->e, en->e, 0);   /* ForgeEventFactory.onStopEntityTracking */
            return 1;
        }
    return 0;
}

/* EntityPlayerMP.entityRemoveQueue: the ids leave as one SPacketDestroyEntities from EntityPlayerMP.onUpdate, which
 * WorldServer.tickPlayers runs at the start of the next updateEntities (sv_tick_world) */
static void queue_removal(ServerPlayer *sp, int id) {
    if (!sp || !sp->c) return;
    if (sp->remove_queue_count == sp->remove_queue_cap) {
        sp->remove_queue_cap = sp->remove_queue_cap ? sp->remove_queue_cap * 2 : 16;
        sp->entity_remove_queue = xrealloc(sp->entity_remove_queue, (size_t)sp->remove_queue_cap * sizeof *sp->entity_remove_queue);
    }
    sp->entity_remove_queue[sp->remove_queue_count++] = id;
}

void sv_track_flush_removals(ServerPlayer *sp) {
    if (!sp || sp->remove_queue_count <= 0) return;
    Buf b = {0};
    pw_varint(&b, sp->remove_queue_count);
    for (int i = 0; i < sp->remove_queue_count; i++) pw_varint(&b, sp->entity_remove_queue[i]);
    sp->remove_queue_count = 0;
    sv_pkt(sp, SP_DESTROY_ENTITIES, &b);
}

/* ================================================================== sending */
static void send_to_tracking(SvTrackEntry *en, int id, const Buf *b) {
    for (int i = 0; i < en->tracking_count; i++) {
        Buf c = {0};
        pw_bytes(&c, b->data, b->len);
        sv_pkt(en->tracking[i], id, &c);
    }
}

static void send_to_tracking_and_self(SvTrackEntry *en, int id, const Buf *b) {
    send_to_tracking(en, id, b);
    ServerPlayer *self = sv_player_of(en->e);
    if (self) {
        Buf c = {0};
        pw_bytes(&c, b->data, b->len);
        sv_pkt(self, id, &c);
    }
}

void sv_track_send_to_tracking(Entity *e, int id, const Buf *b, int and_self) {
    if (!e || !e->world) return;
    SvTracker *t = tracker_of(e->world);
    SvTrackEntry *en = t ? entry_by_id(t, e->id) : NULL;
    if (!en) return;
    if (and_self) send_to_tracking_and_self(en, id, b);
    else send_to_tracking(en, id, b);
}

int sv_track_is_tracking(ServerPlayer *sp, Entity *e) {
    if (!sp || !e || !e->world) return 0;
    SvTracker *t = tracker_of(e->world);
    SvTrackEntry *en = t ? entry_by_id(t, e->id) : NULL;
    return en && tracking_has(en, sp);
}

/* ================================================================== the spawn packets (createSpawnPacket) */
static int pack_angle(float deg) { return (int)floor((double)deg * 256.0 / 360.0); }
static int64_t fixed_pos(double v) { return (int64_t)floor(v * 4096.0); }

static int clamp_velocity(double v) {
    double d = v;
    if (d < -3.9) d = -3.9;
    if (d > 3.9) d = 3.9;
    return (int)(d * 8000.0);
}

/* SPacketSpawnObject's type and data for the entities that are not players, mobs, paintings or XP orbs.
 * Returns 0 for an entity that has no object type (nothing should reach this). */
static int object_spawn(const Entity *e, int *type, int *data, int *hanging) {
    const char *n = short_name(e);
    *data = 0;
    *hanging = 0;
    if (e->kind == ENT_ITEM) { *type = 2; *data = 1; return 1; }
    if (e->kind == ENT_VEHICLE) {
        if (IS(n, "boat")) { *type = 1; return 1; }
        *type = 10;
        *data = entity_get_int(e, "minecart.type", 0);
        return 1;
    }
    if (e->kind == ENT_TNT) { *type = 50; return 1; }
    if (e->kind == ENT_FALLING_BLOCK) { *type = 70; *data = sv_block_state_id(e->fallTile); return 1; }
    if (e->kind == ENT_ARROW) {
        /* 1 + the shootingEntity's id, or the arrow's own when it has none */
        Entity *shooter = projectile_thrower((Entity *)e);
        *type = IS(n, "spectral_arrow") ? 91 : 60;
        *data = 1 + (shooter ? shooter->id : e->id);
        return 1;
    }
    {
        /* EntityFireball: the shootingEntity's id (0 without one); the speed fields are replaced with the
         * acceleration * 8000 by write_spawn_packet */
        double a[3];
        if (projectile_fireball_acceleration((Entity *)e, a)) {
            Entity *shooter = projectile_thrower((Entity *)e);
            *type = IS(n, "small_fireball") ? 64 : IS(n, "dragon_fireball") ? 93 : IS(n, "wither_skull") ? 66 : 63;
            *data = shooter ? shooter->id : 0;
            return 1;
        }
    }
    static const struct { const char *n; int t; } T[] = {
        {"area_effect_cloud", 3}, {"ender_crystal", 51}, {"snowball", 61}, {"egg", 62}, {"fireball", 63},
        {"small_fireball", 64}, {"ender_pearl", 65}, {"wither_skull", 66}, {"shulker_bullet", 67},
        {"llama_spit", 68}, {"eye_of_ender_signal", 72}, {"potion", 73}, {"xp_bottle", 75},
        {"fireworks_rocket", 76}, {"armor_stand", 78}, {"evocation_fangs", 79}, {"dragon_fireball", 93},
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (IS(n, T[i].n)) { *type = T[i].t; return 1; }
    if (IS(n, "fishing_bobber")) {
        *type = 90;
        *data = entity_get_int(e, "fishing_hook.owner_id", 0);
        if (!*data) *data = e->id;
        return 1;
    }
    /* [player agent] the data is facingDirection.getHorizontalIndex() (0 south, 1 west, 2 north, 3 east) */
    if (IS(n, "item_frame")) { *type = 71; *data = entity_get_int(e, "hanging.hindex", 2); *hanging = 1; return 1; }
    if (IS(n, "leash_knot")) { *type = 77; *hanging = 1; return 1; }
    return 0;
}

static void write_uuid_of(Buf *b, const Entity *e) {
    uint8_t u[16];
    const ServerPlayer *sp = sv_player_of(e);
    if (sp) { memcpy(u, sp->uuid, 16); pw_uuid(b, u); return; }
    uuid_to_bytes(e->uuid_most, e->uuid_least, u);
    pw_uuid(b, u);
}

/* 1 when the entity's spawn packet was written into b; *id gets the packet id */
static int write_spawn_packet(Buf *b, SvTrackEntry *en) {
    Entity *e = en->e;
    if (e->kind == ENT_PLAYER) {
        pw_varint(b, e->id);
        write_uuid_of(b, e);
        pw_f64(b, e->posX);
        pw_f64(b, e->posY);
        pw_f64(b, e->posZ);
        pw_u8(b, pack_angle(e->rotationYaw));
        pw_u8(b, pack_angle(e->rotationPitch));
        sv_write_metadata(b, e, 1);
        return SP_SPAWN_PLAYER;
    }
    /* a mod's entity that is not a mob goes the way a mob does, which carries its type id (Forge sends its own
     * EntitySpawnMessage with the same fields) */
    if ((e->lv && e->lv->is_mob) || (!e->lv && e->type && e->type->legacy_id >= 300)) {
        en->last_head = pack_angle(e->rotationYawHead);
        pw_varint(b, e->id);
        write_uuid_of(b, e);
        pw_varint(b, e->type ? e->type->legacy_id : 0);
        pw_f64(b, e->posX);
        pw_f64(b, e->posY);
        pw_f64(b, e->posZ);
        pw_u8(b, pack_angle(e->rotationYaw));
        pw_u8(b, pack_angle(e->rotationPitch));
        pw_u8(b, pack_angle(e->rotationYawHead));
        pw_i16(b, clamp_velocity(e->motionX));
        pw_i16(b, clamp_velocity(e->motionY));
        pw_i16(b, clamp_velocity(e->motionZ));
        sv_write_metadata(b, e, 1);
        return SP_SPAWN_MOB;
    }
    if (entity_is_type(e, "painting")) {
        pw_varint(b, e->id);
        write_uuid_of(b, e);
        pw_string(b, entity_get_string(e, "painting.art", "Kebab"));
        pw_position(b, entity_get_int(e, "hanging.x", (int)floor(e->posX)),
                    entity_get_int(e, "hanging.y", (int)floor(e->posY)),
                    entity_get_int(e, "hanging.z", (int)floor(e->posZ)));
        pw_u8(b, entity_get_int(e, "hanging.hindex", 2));   /* [player agent] getHorizontalIndex */
        return SP_SPAWN_PAINTING;
    }
    if (e->kind == ENT_XP_ORB) {
        pw_varint(b, e->id);
        pw_f64(b, e->posX);
        pw_f64(b, e->posY);
        pw_f64(b, e->posZ);
        pw_i16(b, entity_get_int(e, "xp_orb.value", 0));
        return SP_SPAWN_XP_ORB;
    }
    int type = 0, data = 0, hanging = 0;
    if (!object_spawn(e, &type, &data, &hanging)) return -1;
    pw_varint(b, e->id);
    write_uuid_of(b, e);
    pw_u8(b, type);
    if (hanging) {
        pw_f64(b, entity_get_int(e, "hanging.x", (int)floor(e->posX)));
        pw_f64(b, entity_get_int(e, "hanging.y", (int)floor(e->posY)));
        pw_f64(b, entity_get_int(e, "hanging.z", (int)floor(e->posZ)));
    } else {
        pw_f64(b, e->posX);
        pw_f64(b, e->posY);
        pw_f64(b, e->posZ);
    }
    pw_u8(b, pack_angle(e->rotationPitch));
    pw_u8(b, pack_angle(e->rotationYaw));
    pw_i32(b, data);
    double accel[3];
    if (projectile_fireball_acceleration(e, accel)) {
        /* setSpeedX((int)(accelerationX * 8000.0)): unclamped, cast as Java casts */
        for (int k = 0; k < 3; k++) {
            double v = accel[k] * 8000.0;
            pw_i16(b, (int16_t)(v != v ? 0 : v >= 2147483647.0 ? INT32_MAX : v <= -2147483648.0 ? INT32_MIN : (int32_t)v));
        }
        return SP_SPAWN_OBJECT;
    }
    pw_i16(b, clamp_velocity(e->motionX));
    pw_i16(b, clamp_velocity(e->motionY));
    pw_i16(b, clamp_velocity(e->motionZ));
    return SP_SPAWN_OBJECT;
}

/* ================================================================== attributes, equipment, effects, passengers */
/* the RangedAttribute.setShouldWatch(true) set of SharedMonsterAttributes */
static const int WATCHED_ATTRS[] = {ATTR_MAX_HEALTH, ATTR_MOVEMENT_SPEED, ATTR_FLYING_SPEED, ATTR_ATTACK_SPEED,
                                    ATTR_ARMOR, ATTR_ARMOR_TOUGHNESS, ATTR_LUCK,
                                    ATTR_REACH_DISTANCE};   /* [fgmisc] Forge's, watched; only a player with a mod has it */
#define WATCHED_ATTR_COUNT ((int)(sizeof WATCHED_ATTRS / sizeof WATCHED_ATTRS[0]))

/* ModifiableAttributeInstance.getModifiers: a HashSet of the modifiers of the three operations, so they come out
 * in the order of their UUID hashCode's bucket (table of 16, doubled past 3/4 full) and, within a bucket, in the
 * order the three addAll calls (operation 0, 1, 2) put them in */
static int prop_mod_cap;
static int prop_mod_bucket(const AttrMod *m) {
    int64_t hilo = m->uuid_most ^ m->uuid_least;
    uint32_t h = (uint32_t)((int32_t)(hilo >> 32) ^ (int32_t)hilo);
    h ^= h >> 16;
    return (int)(h & (uint32_t)(prop_mod_cap - 1));
}
static int prop_mod_cmp(const void *pa, const void *pb) {
    const AttrMod *a = *(const AttrMod *const *)pa, *b = *(const AttrMod *const *)pb;
    int ba = prop_mod_bucket(a), bb = prop_mod_bucket(b);
    if (ba != bb) return ba < bb ? -1 : 1;
    if (a->op != b->op) return a->op < b->op ? -1 : 1;
    return a < b ? -1 : a > b;
}

/* one IAttributeInstance as SPacketEntityProperties writes it: the name, the base value, and every modifier with
 * its UUID, amount and operation - the client computes the value from them as the server does */
static void write_property(Buf *body, const Attr *at, const char *name) {
    pw_string(body, name);
    pw_f64(body, at->base);
    const AttrMod *local[32];
    const AttrMod **mods = at->mod_count <= 32 ? local : xmalloc(sizeof(AttrMod *) * (size_t)at->mod_count);
    for (int k = 0; k < at->mod_count; k++) mods[k] = &at->mods[k];
    prop_mod_cap = 16;
    while (at->mod_count > prop_mod_cap * 3 / 4) prop_mod_cap *= 2;
    if (at->mod_count > 1) qsort(mods, (size_t)at->mod_count, sizeof mods[0], prop_mod_cmp);
    pw_varint(body, at->mod_count);
    for (int k = 0; k < at->mod_count; k++) {
        pw_i64(body, mods[k]->uuid_most);
        pw_i64(body, mods[k]->uuid_least);
        pw_f64(body, mods[k]->amount);
        pw_u8(body, mods[k]->op);
    }
    if (mods != local) free((void *)mods);
}

/* AttributeMap.getWatchedAttributes / getDirtyInstances: only the attributes this entity has (a parrot's flying
 * speed, a player's luck), with what the instance holds */
static int write_properties_list(Buf *b, Entity *e, const int *attrs, int n) {
    if (!e->lv) return 0;
    int written = 0;
    Buf body = {0};
    for (int i = 0; i < n; i++) {
        const char *name = attribute_name(attrs[i]);
        if (!name || !e->lv->attr[attrs[i]].registered) continue;
        write_property(&body, &e->lv->attr[attrs[i]], name);
        written++;
    }
    if (written) {
        pw_varint(b, e->id);
        pw_i32(b, written);
        pw_bytes(b, body.data, body.len);
    }
    buf_free(&body);
    return written;
}

void sv_write_equipment(Buf *b, Entity *e, int slot) {
    pw_varint(b, e->id);
    pw_varint(b, slot);
    pw_slot(b, entity_equipment(e, slot));
}

void sv_write_effect(Buf *b, int entity_id, int potion, int amplifier, int duration, int ambient, int particles) {
    pw_varint(b, entity_id);
    pw_u8(b, potion);
    pw_u8(b, amplifier);
    pw_varint(b, duration);
    pw_u8(b, (ambient ? 1 : 0) | (particles ? 2 : 0));
}

void sv_write_passengers(Buf *b, Entity *e) {
    pw_varint(b, e->id);
    pw_varint(b, e->passenger_count);
    for (int i = 0; i < e->passenger_count; i++) pw_varint(b, e->passengers[i] ? e->passengers[i]->id : 0);
}

static int stacks_equal(const ItemStack *a, const ItemStack *b) {
    int ae = stack_empty(a), be = stack_empty(b);
    if (ae || be) return ae && be;
    return a->id == b->id && a->count == b->count && a->damage == b->damage && stack_tags_equal(a, b);
}

/* ================================================================== visibility (updatePlayerEntity) */
/* Entity.chunkCoordX / chunkCoordZ, which World.updateEntityWithOptionalForce sets after the entity's own update (to
 * the new chunk when that one is loaded): entity.c keeps the same pair, so an entity a piston moved later in the tick
 * is still where vanilla's tracker thinks it is. A player's pair comes from the same pass in vanilla, run after the
 * network has moved it and with nothing moving it afterwards; its own position is that pair here, the player's
 * update being the server's movement handling rather than the entity list's. */
static void entity_chunk(const Entity *e, int *cx, int *cz) {
    if (e->kind == ENT_PLAYER) {
        *cx = (int)floor(e->posX) >> 4;
        *cz = (int)floor(e->posZ) >> 4;
        return;
    }
    *cx = e->chunk_x;
    *cz = e->chunk_z;
}

static int player_watching_entity_chunk(ServerPlayer *sp, SvTrackEntry *en) {
    int cx, cz;
    entity_chunk(en->e, &cx, &cz);
    return sv_chunkmap_watching(sp, en->e->world, cx, cz);
}

static void send_spawn_to(SvTrackEntry *en, ServerPlayer *sp) {
    Entity *e = en->e;
    Buf b = {0};
    int id = write_spawn_packet(&b, en);
    if (id < 0) { buf_free(&b); return; }
    tracking_add(en, sp);
    sv_pkt(sp, id, &b);
    /* SPacketEntityMetadata(id, manager, true) unless the manager is empty; ours never is */
    {
        Buf m = {0};
        pw_varint(&m, e->id);
        sv_write_metadata(&m, e, 1);
        sv_pkt(sp, SP_ENTITY_METADATA, &m);
    }
    int velocity = en->send_velocity;
    if (e->lv) {
        Buf p = {0};
        if (write_properties_list(&p, e, WATCHED_ATTRS, WATCHED_ATTR_COUNT)) sv_pkt(sp, SP_ENTITY_PROPERTIES, &p);
        else buf_free(&p);
        if (e->lv->fall_flying) velocity = 1;
    }
    en->last_motion[0] = e->motionX;
    en->last_motion[1] = e->motionY;
    en->last_motion[2] = e->motionZ;
    if (velocity && id != SP_SPAWN_MOB) {
        Buf v = {0};
        pw_varint(&v, e->id);
        pw_i16(&v, clamp_velocity(e->motionX));
        pw_i16(&v, clamp_velocity(e->motionY));
        pw_i16(&v, clamp_velocity(e->motionZ));
        sv_pkt(sp, SP_ENTITY_VELOCITY, &v);
    }
    if (e->lv) {
        for (int slot = EQ_MAINHAND; slot <= EQ_HEAD; slot++) {
            const ItemStack *st = entity_equipment(e, slot);
            if (stack_empty(st)) continue;
            Buf q = {0};
            sv_write_equipment(&q, e, slot);
            sv_pkt(sp, SP_ENTITY_EQUIPMENT, &q);
        }
        if (e->kind == ENT_PLAYER && e->player && e->player->sleeping) {
            Buf u = {0};
            pw_varint(&u, e->id);
            pw_position(&u, e->player->bed_x, e->player->bed_y, e->player->bed_z);
            sv_pkt(sp, SP_USE_BED, &u);
        }
        int n = entity_effect_count(e);
        for (int i = 0; i < n; i++) {
            PotionSpec ps;
            if (!entity_effect_at(e, i, &ps)) continue;
            Buf q = {0};
            sv_write_effect(&q, e->id, ps.potion, ps.amplifier, ps.duration, ps.ambient, ps.particles);
            sv_pkt(sp, SP_ENTITY_EFFECT, &q);
        }
    }
    if (e->passenger_count > 0) {
        Buf q = {0};
        sv_write_passengers(&q, e);
        sv_pkt(sp, SP_SET_PASSENGERS, &q);
    }
    if (e->riding) {
        Buf q = {0};
        sv_write_passengers(&q, e->riding);
        sv_pkt(sp, SP_SET_PASSENGERS, &q);
    }
    /* Entity.addTrackingPlayer (a boss shows its bar to the player) */
    if (g_mods_entity_track_hook) g_mods_entity_track_hook(e, &sp->p->e, 1);
    /* updatePlayerEntity's last line: ForgeEventFactory.onStartEntityTracking, once the client knows the entity */
    mods_event_tracking(&sp->p->e, e, 1);
}

static int is_visible_to(SvTracker *t, SvTrackEntry *en, ServerPlayer *sp) {
    double dx = sp->p->e.posX - (double)en->enc_x / 4096.0;
    double dz = sp->p->e.posZ - (double)en->enc_z / 4096.0;
    int n = en->range < t->max_range ? en->range : t->max_range;
    if (!(dx >= -n && dx <= n && dz >= -n && dz <= n)) return 0;
    /* trackedEntity.isSpectatedByPlayer(playerMP): EntityPlayerMP's override - a spectator sees a player only while
     * that player is not looking through another entity, and nobody else sees a spectator */
    const ServerPlayer *tp = en->e->kind == ENT_PLAYER ? sv_player_of(en->e) : NULL;
    if (tp && tp->p) {
        if (sp->p->game_type == 3) return tp->spectating == NULL;
        if (tp->p->game_type == 3) return 0;
    }
    return 1;
}

/* [bodies] a client that can know a mod's body: the host's own (no connection, or the loopback pipe) or one that came
 * in with FML's marker (a client with the mods, whose handshake checked them); a vanilla client is never sent one */
static int player_has_mods(const ServerPlayer *sp) {
    return !sp->c || sp->c->fml_marker || net_conn_is_pipe(&sp->c->conn);
}

static void update_player_entity(SvTracker *t, SvTrackEntry *en, ServerPlayer *sp) {
    if (!sp->p || sp->p->e.world != t->w) return;
    if (&sp->p->e == en->e) return;
    if (en->e->type && (en->e->type->flags & ETF_BODY) && !player_has_mods(sp)) return;
    if (is_visible_to(t, en, sp)) {
        if (!tracking_has(en, sp) && (player_watching_entity_chunk(sp, en) || entity_is_type(en->e, "leash_knot")))
            send_spawn_to(en, sp);
    } else if (tracking_remove(en, sp)) {
        queue_removal(sp, en->id);
        if (g_mods_entity_track_hook) g_mods_entity_track_hook(en->e, &sp->p->e, 0);   /* removeTrackingPlayer */
    }
}

/* EntityTrackerEntry.updatePlayerEntities(world.playerEntities): not a player the End's exit portal took out of the
 * world (World.removeEntity), which untrack has already made every entry forget */
static void update_player_entities(SvTracker *t, SvTrackEntry *en) {
    for (int i = 0; i < g_server.player_count; i++)
        if (sv_player_in_world(g_server.players[i], t->w)) update_player_entity(t, en, g_server.players[i]);
}

/* ================================================================== sendMetadata (dirty diff) */
/* EntityTrackerEntry.sendMetadata builds every tracked entity's whole set each tick only to find it unchanged as a
 * rule; the set is built into this one (the server thread's), whose slots' buffers are reused from entity to entity
 * rather than allocated and freed some fifteen times an entity a tick. When the set changed it is swapped with the
 * entry's, whose buffers come here for the next build. sv_track_free gives them back. */
static MetaSet g_meta_scratch;
static Buf g_attr_scratch;   /* send_metadata's attribute signatures (the tracker's thread) */

static void send_metadata(SvTrackEntry *en) {
    Entity *e = en->e;
    MetaSet *cur = &g_meta_scratch;
    meta_build(cur, e);
    Buf b = {0};
    int dirty = 0;
    for (int i = 0; i < cur->n; i++) {
        int same = 0;
        if (en->meta_known)
            for (int j = 0; j < en->meta.n; j++)
                if (en->meta.v[j].index == cur->v[i].index) { same = meta_same(&en->meta.v[j], &cur->v[i]); break; }
        if (same) continue;
        meta_write_entry(&b, &cur->v[i]);
        dirty = 1;
    }
    if (dirty) {
        pw_u8(&b, 0xFF);
        Buf pkt = {0};
        pw_varint(&pkt, e->id);
        pw_bytes(&pkt, b.data, b.len);
        send_to_tracking_and_self(en, SP_ENTITY_METADATA, &pkt);
        buf_free(&pkt);
        MetaSet old = en->meta;
        en->meta = *cur;
        *cur = old;
        en->meta_known = 1;
    }
    buf_free(&b);
    /* AttributeMap.getDirtyInstances: the watched attributes whose base value or modifiers changed since the last
     * look (the instance's flagForUpdate), compared by what would be written for them */
    if (e->lv) {
        int dirty_attrs[WATCHED_ATTR_COUNT], nd = 0;
        for (int i = 0; i < WATCHED_ATTR_COUNT; i++) {
            int a = WATCHED_ATTRS[i];
            uint64_t sig = 1469598103934665603ULL;
            if (e->lv->attr[a].registered) {
                Buf *one = &g_attr_scratch;   /* written, hashed and written over: no allocation per attribute */
                one->len = 0;
                write_property(one, &e->lv->attr[a], "");
                for (size_t k = 0; k < one->len; k++) sig = (sig ^ one->data[k]) * 1099511628211ULL;
            }
            if (!en->attr_known || sig != en->attr_sig[a]) dirty_attrs[nd++] = a;
            en->attr_sig[a] = sig;
        }
        if (en->attr_known && nd) {
            Buf p = {0};
            if (write_properties_list(&p, e, dirty_attrs, nd)) send_to_tracking_and_self(en, SP_ENTITY_PROPERTIES, &p);
            buf_free(&p);
        } else if (!en->attr_known && e->kind == ENT_PLAYER) {
            /* [fgmisc] a player's own client: the instances its joining left dirty (applyEntityAttributes' bases,
             * readEntityFromNBT's saved ones, a mod's modifier at login - REACH_DISTANCE) go to it at the first
             * look, as getDirtyInstances sends them to the player itself (the trackers had them with the spawn) */
            ServerPlayer *self = sv_player_of(e);
            Buf p = {0};
            if (self && write_properties_list(&p, e, WATCHED_ATTRS, WATCHED_ATTR_COUNT)) sv_pkt(self, SP_ENTITY_PROPERTIES, &p);
            else buf_free(&p);
        }
        en->attr_known = 1;
        /* EntityLiving.updateEquipmentIfNeeded: a changed slot goes out as SPacketEntityEquipment */
        for (int slot = EQ_MAINHAND; slot <= EQ_HEAD; slot++) {
            const ItemStack *st = entity_equipment(e, slot);
            if (en->equip_known && stacks_equal(st, &en->equip_last[slot])) continue;
            stack_free(&en->equip_last[slot]);
            en->equip_last[slot] = stack_copy(st);
            if (!en->equip_known) continue;
            Buf q = {0};
            sv_write_equipment(&q, e, slot);
            send_to_tracking(en, SP_ENTITY_EQUIPMENT, &q);
            buf_free(&q);
        }
        en->equip_known = 1;
    }
}

/* ================================================================== EntityTrackerEntry.updatePlayerList */
static void entry_update(SvTracker *t, SvTrackEntry *en) {
    Entity *e = en->e;
    en->player_entities_updated = 0;
    if (e->type && (e->type->flags & ETF_BODY)) {
        /* [bodies] a body's moves go on its own channel (mod_lua_body.c) and none on vanilla's: its entry only keeps
         * where it is, which is where the visibility test (isVisibleTo) measures from */
        en->enc_x = fixed_pos(e->posX);
        en->enc_y = fixed_pos(e->posY);
        en->enc_z = fixed_pos(e->posZ);
    }
    double ddx = e->posX - en->last_x, ddy = e->posY - en->last_y, ddz = e->posZ - en->last_z;
    if (!en->updated_visibility || ddx * ddx + ddy * ddy + ddz * ddz > 16.0) {
        en->last_x = e->posX;
        en->last_y = e->posY;
        en->last_z = e->posZ;
        en->updated_visibility = 1;
        en->player_entities_updated = 1;
        update_player_entities(t, en);
    }
    /* getPassengers().equals(this.passengers) */
    int changed = e->passenger_count != en->passenger_count;
    for (int i = 0; !changed && i < e->passenger_count; i++)
        if (en->passengers[i] != (e->passengers[i] ? e->passengers[i]->id : 0)) changed = 1;
    if (changed) {
        en->passenger_count = e->passenger_count;
        en->passengers = xrealloc(en->passengers, sizeof(int) * (size_t)(e->passenger_count + 1));
        for (int i = 0; i < e->passenger_count; i++) en->passengers[i] = e->passengers[i] ? e->passengers[i]->id : 0;
        Buf b = {0};
        sv_write_passengers(&b, e);
        send_to_tracking(en, SP_SET_PASSENGERS, &b);
        buf_free(&b);
    }
    /* [items] an item frame: its map goes to every player of the world every tenth update, then sendMetadata */
    if (entity_is_type(e, "item_frame") && en->update_counter % 10 == 0) {
        sv_frame_maps(t->w, e);
        send_metadata(en);
    }
    int freq = en->update_freq > 0 ? en->update_freq : 1;
    if (en->update_counter % freq == 0 || e->isAirBorne) {
        if (e->riding) {
            int yaw = pack_angle(e->rotationYaw), pitch = pack_angle(e->rotationPitch);
            int rotated = abs(yaw - en->enc_yaw) >= 1 || abs(pitch - en->enc_pitch) >= 1;
            if (rotated) {
                Buf b = {0};
                pw_varint(&b, e->id);
                pw_u8(&b, yaw);
                pw_u8(&b, pitch);
                pw_bool(&b, e->onGround);
                send_to_tracking(en, SP_ENTITY_LOOK, &b);
                buf_free(&b);
                en->enc_yaw = yaw;
                en->enc_pitch = pitch;
            }
            en->enc_x = fixed_pos(e->posX);
            en->enc_y = fixed_pos(e->posY);
            en->enc_z = fixed_pos(e->posZ);
            send_metadata(en);
            en->riding_entity = 1;
        } else {
            en->ticks_since_forced_teleport++;
            int64_t nx = fixed_pos(e->posX), ny = fixed_pos(e->posY), nz = fixed_pos(e->posZ);
            int yaw = pack_angle(e->rotationYaw), pitch = pack_angle(e->rotationPitch);
            int64_t dx = nx - en->enc_x, dy = ny - en->enc_y, dz = nz - en->enc_z;
            int moved = dx * dx + dy * dy + dz * dz >= 128 || en->update_counter % 60 == 0;
            int rotated = abs(yaw - en->enc_yaw) >= 1 || abs(pitch - en->enc_pitch) >= 1;
            Buf b = {0};
            int packet = -1;
            if (en->update_counter > 0 || e->kind == ENT_ARROW) {
                if (dx < -32768 || dx >= 32768 || dy < -32768 || dy >= 32768 || dz < -32768 || dz >= 32768 ||
                    en->ticks_since_forced_teleport > 400 || en->riding_entity || en->on_ground != e->onGround) {
                    en->on_ground = e->onGround;
                    en->ticks_since_forced_teleport = 0;
                    en->updated_visibility = 0;                  /* resetPlayerVisibility */
                    pw_varint(&b, e->id);
                    pw_f64(&b, e->posX);
                    pw_f64(&b, e->posY);
                    pw_f64(&b, e->posZ);
                    pw_u8(&b, yaw);
                    pw_u8(&b, pitch);
                    pw_bool(&b, e->onGround);
                    packet = SP_ENTITY_TELEPORT;
                } else if ((moved && rotated) || e->kind == ENT_ARROW) {
                    pw_varint(&b, e->id);
                    pw_i16(&b, (int)dx);
                    pw_i16(&b, (int)dy);
                    pw_i16(&b, (int)dz);
                    pw_u8(&b, yaw);
                    pw_u8(&b, pitch);
                    pw_bool(&b, e->onGround);
                    packet = SP_ENTITY_LOOK_MOVE;
                } else if (moved) {
                    pw_varint(&b, e->id);
                    pw_i16(&b, (int)dx);
                    pw_i16(&b, (int)dy);
                    pw_i16(&b, (int)dz);
                    pw_bool(&b, e->onGround);
                    packet = SP_ENTITY_REL_MOVE;
                } else if (rotated) {
                    pw_varint(&b, e->id);
                    pw_u8(&b, yaw);
                    pw_u8(&b, pitch);
                    pw_bool(&b, e->onGround);
                    packet = SP_ENTITY_LOOK;
                }
            }
            int velocity = en->send_velocity || (e->lv && e->lv->fall_flying);
            if (velocity && en->update_counter > 0) {
                double vx = e->motionX - en->last_motion[0], vy = e->motionY - en->last_motion[1], vz = e->motionZ - en->last_motion[2];
                double d = vx * vx + vy * vy + vz * vz;
                if (d > 4.0e-4 || (d > 0.0 && e->motionX == 0.0 && e->motionY == 0.0 && e->motionZ == 0.0)) {
                    en->last_motion[0] = e->motionX;
                    en->last_motion[1] = e->motionY;
                    en->last_motion[2] = e->motionZ;
                    Buf v = {0};
                    pw_varint(&v, e->id);
                    pw_i16(&v, clamp_velocity(en->last_motion[0]));
                    pw_i16(&v, clamp_velocity(en->last_motion[1]));
                    pw_i16(&v, clamp_velocity(en->last_motion[2]));
                    send_to_tracking(en, SP_ENTITY_VELOCITY, &v);
                    buf_free(&v);
                }
            }
            if (packet >= 0) send_to_tracking(en, packet, &b);
            buf_free(&b);
            send_metadata(en);
            if (moved) { en->enc_x = nx; en->enc_y = ny; en->enc_z = nz; }
            if (rotated) { en->enc_yaw = yaw; en->enc_pitch = pitch; }
            en->riding_entity = 0;
        }
        int head = pack_angle(e->rotationYawHead);
        if (abs(head - en->last_head) >= 1) {
            Buf b = {0};
            pw_varint(&b, e->id);
            pw_u8(&b, head);
            send_to_tracking(en, SP_ENTITY_HEAD_LOOK, &b);
            buf_free(&b);
            en->last_head = head;
        }
        e->isAirBorne = 0;
    }
    en->update_counter++;
    if (e->velocity_changed) {
        Buf v = {0};
        pw_varint(&v, e->id);
        pw_i16(&v, clamp_velocity(e->motionX));
        pw_i16(&v, clamp_velocity(e->motionY));
        pw_i16(&v, clamp_velocity(e->motionZ));
        send_to_tracking_and_self(en, SP_ENTITY_VELOCITY, &v);
        buf_free(&v);
        e->velocity_changed = 0;
    }
}

/* EntityPlayer.attackTargetEntityWithCurrentItem, for a victim that is an EntityPlayerMP whose velocity the hit
 * changed: SPacketEntityVelocity to that player alone, at once (the caller then clears velocityChanged and puts the
 * server's motion back, so the tracker sends nothing). 0 when e is no served player. */
int server_send_own_velocity(Entity *e) {
    ServerPlayer *sp = g_server.running && e && e->kind == ENT_PLAYER ? sv_player_of(e) : NULL;
    if (!sp || !sp->c) return 0;
    Buf v = {0};
    pw_varint(&v, e->id);
    pw_i16(&v, clamp_velocity(e->motionX));
    pw_i16(&v, clamp_velocity(e->motionY));
    pw_i16(&v, clamp_velocity(e->motionZ));
    sv_pkt(sp, SP_ENTITY_VELOCITY, &v);
    buf_free(&v);
    return 1;
}

/* ================================================================== track / untrack */
static SvTrackEntry *track_entity(SvTracker *t, Entity *e) {
    int range = 0, freq = 0, velocity = 0;
    if (!track_params(e, &range, &freq, &velocity)) return NULL;
    SvTrackEntry *en = xcalloc(1, sizeof *en);
    en->e = e;
    en->id = e->id;
    en->range = range;
    en->update_freq = freq;
    en->send_velocity = velocity;
    en->enc_x = fixed_pos(e->posX);
    en->enc_y = fixed_pos(e->posY);
    en->enc_z = fixed_pos(e->posZ);
    en->enc_yaw = pack_angle(e->rotationYaw);
    en->enc_pitch = pack_angle(e->rotationPitch);
    en->last_head = pack_angle(e->rotationYawHead);
    en->on_ground = e->onGround;
    if (t->entry_count == t->entry_cap) {
        t->entry_cap = t->entry_cap ? t->entry_cap * 2 : 64;
        t->entries = xrealloc(t->entries, (size_t)t->entry_cap * sizeof *t->entries);
    }
    t->entries[t->entry_count++] = en;
    entry_hash_insert(t, en);
    update_player_entities(t, en);
    return en;
}

static void entry_free(SvTrackEntry *en) {
    free(en->passengers);
    meta_clear(&en->meta);
    for (int i = 0; i < 6; i++) stack_free(&en->equip_last[i]);
    free(en->tracking);
    free(en);
}

static void untrack_at(SvTracker *t, int index) {
    SvTrackEntry *en = t->entries[index];
    for (int i = 0; i < en->tracking_count; i++) {
        queue_removal(en->tracking[i], en->id);
        /* sendDestroyEntityPacketToTrackedPlayers: removeTrackingPlayer for each */
        if (g_mods_entity_track_hook && en->tracking[i]->p) g_mods_entity_track_hook(en->e, &en->tracking[i]->p->e, 0);
    }
    entry_hash_remove(t, en);
    memmove(t->entries + index, t->entries + index + 1, sizeof *t->entries * (size_t)(t->entry_count - index - 1));
    t->entry_count--;
    entry_free(en);
}

/* WorldServer.addWeatherEffect: lightning is not tracked at all.  It is sent once, as SPacketSpawnGlobalEntity,
 * to every player within 512 blocks, and the client animates and removes it by itself. */
static void announce_global(SvTracker *t, Entity *e) {
    if (!entity_is_type(e, "lightning_bolt")) return;
    for (int i = 0; i < t->announced_count; i++) if (t->announced[i] == e->id) return;
    if (t->announced_count == SV_MAX_ANNOUNCED) t->announced_count = 0;     /* a ring: bolts live 3 ticks */
    t->announced[t->announced_count++] = e->id;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp->p || sp->p->e.world != t->w) continue;
        double dx = sp->p->e.posX - e->posX, dy = sp->p->e.posY - e->posY, dz = sp->p->e.posZ - e->posZ;
        if (dx * dx + dy * dy + dz * dz >= 512.0 * 512.0) continue;
        Buf b = {0};
        pw_varint(&b, e->id);
        pw_u8(&b, 1);                                                       /* EnumGlobalEntity.LIGHTNING_BOLT */
        pw_f64(&b, e->posX);
        pw_f64(&b, e->posY);
        pw_f64(&b, e->posZ);
        sv_pkt(sp, SP_SPAWN_GLOBAL_ENTITY, &b);
    }
}

/* ================================================================== the module entry points */
/* World.onEntityAdded -> ServerWorldEventHandler.onEntityAdded -> EntityTracker.track: an entry, tested against every
 * player there and then (updatePlayerEntities); a lightning bolt is announced instead (addWeatherEffect) */
void sv_track_entity_added(World *w, Entity *e) {
    if (!w || w->is_remote || !e || e->isDead) return;
    SvTracker *t = tracker_of(w);
    if (!t || entry_by_id(t, e->id)) return;
    if (!track_entity(t, e)) announce_global(t, e);
}

void sv_track_init(World *w) {
    if (!w || tracker_of(w)) return;
    if (g_tracker_cap < SV_MAX_WORLDS) {
        g_trackers = xrealloc(g_trackers, sizeof *g_trackers * (size_t)SV_MAX_WORLDS);
        memset(g_trackers + g_tracker_cap, 0, sizeof *g_trackers * (size_t)(SV_MAX_WORLDS - g_tracker_cap));
        g_tracker_cap = SV_MAX_WORLDS;
    }
    for (int i = 0; i < SV_MAX_TRACKERS; i++)
        if (!g_trackers[i]) {
            SvTracker *t = xcalloc(1, sizeof *t);
            t->w = w;
            t->max_range = (g_server.view_distance > 0 ? g_server.view_distance : 10) * 16 - 16;
            g_trackers[i] = t;
            /* a world the server takes over already has its loaded entities: they were added before there was a
             * tracker to tell, so they are tracked now, in the order they came into the world */
            int n = world_entity_count(w);
            for (int k = 0; k < n; k++) {
                Entity *e = world_entity_at(w, k);
                if (e && !e->isDead && !entry_by_id(t, e->id) && !track_entity(t, e)) announce_global(t, e);
            }
            return;
        }
}

void sv_track_free(World *w) {
    meta_clear(&g_meta_scratch);   /* send_metadata's buffers (made again when a set is next built) */
    buf_free(&g_attr_scratch);
    for (int i = 0; i < SV_MAX_TRACKERS; i++) {
        SvTracker *t = g_trackers[i];
        if (!t || t->w != w) continue;
        for (int k = 0; k < t->entry_count; k++) entry_free(t->entries[k]);
        free(t->entries);
        free(t->hash);
        free(t);
        g_trackers[i] = NULL;
        return;
    }
}

void sv_track_set_view(World *w, int view) {
    SvTracker *t = tracker_of(w);
    if (t) t->max_range = view * 16 - 16;
}

void sv_track_player_added(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    SvTracker *t = tracker_of(sp->p->e.world);
    if (!t) return;
    sp->tracked_self = 1;
    /* EntityTracker.track(player): the new player's own entry, then every other entry tested against it */
    if (!entry_by_id(t, sp->p->e.id)) track_entity(t, &sp->p->e);
    for (int i = 0; i < t->entry_count; i++)
        if (t->entries[i]->e != &sp->p->e) update_player_entity(t, t->entries[i], sp);
}

/* World.onEntityRemoved, called the moment an entity is actually let go (entity.c: a chunk unloaded under it, or it
 * died and world_remove_dead_entities collected it), just before it is freed: the entry goes with it, so nothing
 * afterwards - sendLeashedEntitiesInChunk for a chunk sent to a player changing dimension, for one - can read a
 * dangling Entity *. */
void sv_track_entity_removed(World *w, Entity *e) {
    SvTracker *t = tracker_of(w);
    if (!t || !e) return;
    /* a spectator's camera on it: vanilla's onUpdate would find it dead next tick and let go; the entity is about
     * to be freed here, so the camera comes back now */
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i]->spectating == e) sv_set_spectating(g_server.players[i], NULL);
    SvTrackEntry *en = entry_by_id(t, e->id);   /* the id hash first: most removals are of something untracked */
    if (!en || en->e != e) return;
    for (int i = t->entry_count - 1; i >= 0; i--)
        if (t->entries[i] == en) { untrack_at(t, i); return; }
}

void sv_track_player_removed(ServerPlayer *sp, World *w) {
    SvTracker *t = tracker_of(w);
    if (t) {
        for (int i = t->entry_count - 1; i >= 0; i--) {
            SvTrackEntry *en = t->entries[i];
            if (en->e == &sp->p->e) { untrack_at(t, i); continue; }
            if (tracking_remove(en, sp) && g_mods_entity_track_hook && sp->p)   /* removeTrackedPlayerSymmetric */
                g_mods_entity_track_hook(en->e, &sp->p->e, 0);
        }
    }
    free(sp->entity_remove_queue);
    sp->entity_remove_queue = NULL;
    sp->remove_queue_count = sp->remove_queue_cap = 0;
    sp->tracked_self = 0;
}

/* EntityPlayerMP.updatePotionMetadata (potion.c calls it whenever potionsNeedUpdate is handled on the server): a
 * spectator gets resetPotionEffectMetadata and setInvisible(true) instead of what its effects say; then
 * EntityTracker.updateVisibility */
void sv_player_potion_metadata(Entity *player) {
    ServerPlayer *sp = sv_player_of(player);
    if (!sp || !sp->p) return;
    Living *lv = entity_living(player);
    if (sp->p->game_type == 3) {
        if (lv) { lv->potion_color = 0; lv->potion_ambient = 0; }
        player->invisible = 1;
    } else if (lv && lv->effect_count == 0) {
        player->invisible = 0;              /* EntityLivingBase.updatePotionMetadata: no effects, setInvisible(false) */
    }
    sv_track_update_visibility(sp);
}

void sv_track_update_visibility(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    SvTracker *t = tracker_of(sp->p->e.world);
    if (!t) return;
    for (int i = 0; i < t->entry_count; i++) {
        SvTrackEntry *en = t->entries[i];
        if (en->e == &sp->p->e) update_player_entities(t, en);
        else update_player_entity(t, en, sp);
    }
}

/* EntityTracker.sendLeashedEntitiesInChunk: a chunk has just been sent, so everything standing in it is tested
 * against this player, and the leads and passengers of what is already tracked are re-sent. */
void sv_track_chunk_sent(ServerPlayer *sp, World *w, int cx, int cz) {
    SvTracker *t = tracker_of(w);
    if (!t || !sp || !sp->p) return;
    for (int i = 0; i < t->entry_count; i++) {
        SvTrackEntry *en = t->entries[i];
        Entity *e = en->e;
        int ecx, ecz;
        entity_chunk(e, &ecx, &ecz);
        if (e == &sp->p->e || ecx != cx || ecz != cz) continue;
        update_player_entity(t, en, sp);
        if (e->lv && e->lv->leashed && e->lv->leash_holder) {
            Buf b = {0};
            pw_i32(&b, e->id);
            pw_i32(&b, e->lv->leash_holder->id);
            sv_pkt(sp, SP_ENTITY_ATTACH, &b);
        }
        if (e->passenger_count > 0) {
            Buf b = {0};
            sv_write_passengers(&b, e);
            sv_pkt(sp, SP_SET_PASSENGERS, &b);
        }
    }
}

void sv_track_tick(World *w) {
    SvTracker *t = tracker_of(w);
    if (!t) return;

    /* EntityTracker.tick: updatePlayerList for every entry, then the players who moved re-test everything else */
    ServerPlayer *moved[SERVER_MAX_PLAYERS];
    int moved_count = 0;
    for (int i = 0; i < t->entry_count; i++) {
        SvTrackEntry *en = t->entries[i];
        entry_update(t, en);
        if (en->player_entities_updated) {
            ServerPlayer *sp = sv_player_of(en->e);
            if (sp && moved_count < SERVER_MAX_PLAYERS) moved[moved_count++] = sp;
        }
    }
    for (int k = 0; k < moved_count; k++)
        for (int i = 0; i < t->entry_count; i++)
            if (t->entries[i]->e != &moved[k]->p->e) update_player_entity(t, t->entries[i], moved[k]);
    /* [particles] the removals queued here and in the entity loop are not flushed now: EntityPlayerMP.onUpdate sends
     * them in the next tick, before the regular entities (sv_tick_world). A mob that died in this tick is therefore
     * destroyed on its clients a tick after its server copy's deathTime reached 20 - by then each client's own copy
     * has counted to 20 as well and made its death puffs (EntityLivingBase.onDeathUpdate), which it never did when
     * the SPacketDestroyEntities left at the end of this tick. */
}

/* ================================================================== one-off entity packets */
int sv_entity_status(Entity *e, int status) {
    if (!e || !e->world) return 0;
    Buf b = {0};
    pw_i32(&b, e->id);
    pw_u8(&b, status);
    sv_track_send_to_tracking(e, SP_ENTITY_STATUS, &b, 1);
    buf_free(&b);
    return 1;
}

void sv_entity_animation(Entity *e, int anim, int and_self) {
    if (!e || !e->world) return;
    Buf b = {0};
    pw_varint(&b, e->id);
    pw_u8(&b, anim);
    sv_track_send_to_tracking(e, SP_ANIMATION, &b, and_self);
    buf_free(&b);
}

/* EntityLivingBase.onItemPickup: SPacketCollectItem to everyone tracking the collected entity (entity.c hook) */
int sv_entity_collect(Entity *collector, Entity *item, int amount) {
    if (!g_server.running || !collector || !item || !item->world) return 0;
    if (!tracker_of(item->world)) return 0;
    Buf b = {0};
    pw_varint(&b, item->id);
    pw_varint(&b, collector->id);
    pw_varint(&b, amount);
    sv_track_send_to_tracking(item, SP_COLLECT_ITEM, &b, 1);
    buf_free(&b);
    return 1;
}

/* ================================================================== the Forge layer's EntityTracker views [fgmisc] */

/* EntityTracker.entries: the tracked entities' ids (at most max); the count */
int sv_track_ids(World *w, int *out, int max) {
    SvTracker *t = tracker_of(w);
    if (!t) return 0;
    int n = 0;
    for (int i = 0; i < t->entry_count && n < max; i++) out[n++] = t->entries[i]->id;
    return n;
}

/* EntityTrackerEntry.trackingPlayers: the entity ids of the players tracking entity id; -1 when it is not tracked */
int sv_track_watchers(World *w, int id, int *out, int max) {
    SvTracker *t = tracker_of(w);
    SvTrackEntry *en = t ? entry_by_id(t, id) : NULL;
    if (!en) return -1;
    int n = 0;
    for (int i = 0; i < en->tracking_count && n < max; i++)
        if (en->tracking[i]->p) out[n++] = en->tracking[i]->p->e.id;
    return n;
}

/* op 0 EntityTrackerEntry.isVisibleTo(sp), 1 updatePlayerEntity(sp), 2 trackingPlayers.remove(sp): forgotten without a
 * packet (the next update sends the entity again, as vanilla's does) - 1 when it was there */
int sv_track_player_op(World *w, int id, ServerPlayer *sp, int op) {
    SvTracker *t = tracker_of(w);
    SvTrackEntry *en = t ? entry_by_id(t, id) : NULL;
    if (!en || !sp || !sp->p) return 0;
    switch (op) {
    case 0: return is_visible_to(t, en, sp);
    case 1: update_player_entity(t, en, sp); return 1;
    case 2:
        for (int i = 0; i < en->tracking_count; i++)
            if (en->tracking[i] == sp) {
                memmove(en->tracking + i, en->tracking + i + 1, sizeof *en->tracking * (size_t)(en->tracking_count - i - 1));
                en->tracking_count--;
                return 1;
            }
        return 0;
    default: return 0;
    }
}
