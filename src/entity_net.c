/* entity_net.c - the multiplayer client side of the entity system (WorldClient / NetHandlerPlayClient entity parts):
 * creating entities from SPacketSpawnMob ids, applying EntityDataManager entries (1.12.2 DataParameter layout per
 * class), equipment, server positions and Entity.setPositionAndRotationDirect interpolation, and the client-only
 * entity update for remote worlds (no AI, no server physics). Per-type state is written through the EntityVT
 * set_int / set_float / set_stack hooks of the mob files (same keys as the renderer accessors in entity.h). */
#include "entity_internal.h"
#include "net.h"
#include <math.h>

/* DataSerializers registration order (1.12.2) */
enum { SER_BYTE, SER_VARINT, SER_FLOAT, SER_STRING, SER_TEXT, SER_ITEM, SER_BOOL, SER_ROTATIONS, SER_POS, SER_OPT_POS,
       SER_FACING, SER_OPT_UUID, SER_OPT_BLOCK, SER_NBT };

typedef struct {
    int type;
    int i;                  /* byte (signed), varint, boolean, facing, block state id, "present" for optionals */
    float f, rot[3];
    char *s;
    ItemStack stack;        /* owned until a handler takes it (then zeroed) */
    int x, y, z;
    int64_t most, least;
    Nbt *nbt;               /* SER_NBT; owned until a handler takes it (then NULL) */
} MetaValue;

static int read_value(MetaValue *v, int type, PRead *r) {
    memset(v, 0, sizeof *v);
    v->type = type;
    switch (type) {
    case SER_BYTE: v->i = pr_i8(r); break;
    case SER_VARINT: case SER_FACING: case SER_OPT_BLOCK: v->i = pr_varint(r); break;
    case SER_FLOAT: v->f = pr_f32(r); break;
    case SER_STRING: case SER_TEXT: v->s = pr_string_alloc(r, 32767); break;
    case SER_ITEM: v->stack = pr_slot(r); break;
    case SER_BOOL: v->i = pr_bool(r); break;
    case SER_ROTATIONS: v->rot[0] = pr_f32(r); v->rot[1] = pr_f32(r); v->rot[2] = pr_f32(r); break;
    case SER_POS: pr_position(r, &v->x, &v->y, &v->z); v->i = 1; break;
    case SER_OPT_POS: v->i = pr_bool(r); if (v->i) pr_position(r, &v->x, &v->y, &v->z); break;
    case SER_OPT_UUID:
        v->i = pr_bool(r);
        if (v->i) {
            uint8_t u[16];
            pr_uuid(r, u);
            for (int k = 0; k < 8; k++) { v->most = (int64_t)(((uint64_t)v->most << 8) | u[k]); v->least = (int64_t)(((uint64_t)v->least << 8) | u[8 + k]); }
        }
        break;
    case SER_NBT: v->nbt = pr_nbt(r); break;
    default: return 0;
    }
    return !r->err;
}

static const char *short_name(const Entity *e) {
    const char *base = entity_type_base_name(e->type);
    if (base) return base;   /* a mod type behaves as its base */
    const char *n = entity_type_name(e);
    return !strncmp(n, "minecraft:", 10) ? n + 10 : n;
}
#define IS(n, s) (!strcmp((n), (s)))

/* Block.getStateId (id | meta << 12) -> renderer key encoding (id << 4 | meta), 0 = none */
static int state_key(int sid) { return sid ? ((sid & 4095) << 4) | ((sid >> 12) & 15) : 0; }

/* ------------------------------------------------------------------ setters */
int entity_set_int(Entity *e, const char *key, int value) {
    if (!e || !key || !e->type) return 0;
    const EntityVT *vt = entity_vt(e);
    return vt->set_int ? vt->set_int(e, key, value) : 0;
}

int entity_set_float(Entity *e, const char *key, float value) {
    if (!e || !key || !e->type) return 0;
    const EntityVT *vt = entity_vt(e);
    return vt->set_float ? vt->set_float(e, key, value) : 0;
}

int entity_set_stack(Entity *e, const char *key, ItemStack stack) {
    if (!e || !key || !e->type) return 0;
    const EntityVT *vt = entity_vt(e);
    return vt->set_stack ? vt->set_stack(e, key, stack) : 0;
}

/* moves v->stack into a set_stack hook; the stack is freed by the caller when not taken */
static void give_stack(Entity *e, const char *key, MetaValue *v) {
    if (v->type != SER_ITEM) return;
    if (entity_set_stack(e, key, v->stack)) memset(&v->stack, 0, sizeof v->stack);
}

/* ------------------------------------------------------------------ creation */
Entity *entity_create_by_legacy_id(World *w, int type_id, int object_data) {
    (void)object_data;
    const EntityType *t = entity_type_by_legacy_id(type_id);
    /* NetHandlerPlayClient.handleSpawnMob casts to EntityLivingBase: only living types - but a mod's other entities
     * arrive the same way (Forge's EntitySpawnMessage carries the same fields for any mod entity) */
    if (!t || (t->flags & ETF_UNKNOWN)) return NULL;
    if (!(t->flags & ETF_LIVING) && t->legacy_id < 300) return NULL;
    Entity *e = entity_create(w, t);
    if (e && e->lv) living_enable_persistence(e);
    return e;
}

void entity_set_equipment(Entity *e, int slot, ItemStack stack) {
    /* the local player's equipment comes from its inventory window */
    if (!e || slot < EQ_MAINHAND || slot > EQ_HEAD || e->player || !e->lv) { stack_free(&stack); return; }
    living_set_slot(e, slot, stack);
}

/* ------------------------------------------------------------------ EntityDataManager entries */
/* Entity: 0 flags, 1 air, 2 custom name, 3 custom name visible, 4 silent, 5 no gravity */
static void apply_entity(Entity *e, int index, const MetaValue *v, int local) {
    switch (index) {
    case 0: {
        if (v->type != SER_BYTE) return;
        int f = v->i & 0xFF;
        if (!local) {
            e->sneaking = (f & 0x02) != 0;
            e->sprinting = (f & 0x08) != 0;
            /* Entity.isBurning on a remote world: fire > 0 || getFlag(0) */
            e->fire = (f & 0x01) ? (e->fire > 0 ? e->fire : 1) : 0;
        } else {
            e->fire_flag = (f & 0x01) != 0;     /* the local player burns as the server says (a mod's setFire) */
        }
        /* flag 7 (isElytraFlying) is the server's for every entity, the local EntityPlayerSP included: only
         * EntityLivingBase.updateElytra on the server and EntityPlayerMP.setElytraFlying (START_FALL_FLYING) set
         * it, so without it the local player never glided after the server accepted the start */
        if (e->lv) e->lv->fall_flying = (f & 0x80) != 0;
        e->invisible = (f & 0x20) != 0;
        e->glowing = (f & 0x40) != 0;
        return;
    }
    case 1: if (v->type == SER_VARINT && !local) e->air = v->i; return;
    case 2:
        if (v->type != SER_STRING) return;
        free(e->custom_name);
        e->custom_name = v->s && v->s[0] ? xstrdup(v->s) : NULL;
        return;
    case 3: if (v->type == SER_BOOL) e->custom_name_visible = v->i; return;
    case 4: if (v->type == SER_BOOL) e->silent = v->i; return;
    case 5: if (v->type == SER_BOOL) e->no_gravity = v->i; return;
    default: return;
    }
}

/* EntityLivingBase: 6 hand states, 7 health, 8 potion color, 9 potion ambient, 10 arrows */
static void apply_living_base(Entity *e, int index, const MetaValue *v, int local) {
    Living *lv = e->lv;
    switch (index) {
    case 6: {
        if (v->type != SER_BYTE) return;
        int active = (v->i & 1) != 0, hand = (v->i & 2) ? 1 : 0;
        if (local) {
            /* EntityPlayerSP.notifyDataManagerChange(HAND_STATES): the server started or stopped the hand - an axe
             * disabling the shield, a use the server finished or refused - and the client follows the change
             * (setActiveHand / resetActiveHand; no packet goes back, and a bow is not released) */
            int player_is_hand_active(Player *p);
            void player_set_active_hand(Entity *e, int hand);
            Player *p = e->player;
            if (active && !player_is_hand_active(p)) player_set_active_hand(e, hand);
            else if (!active && player_is_hand_active(p)) { p->using_hand = 0; p->item_in_use_count = 0; }
            return;
        }
        /* EntityLivingBase.notifyDataManagerChange(HAND_STATES) on the client: a hand that became active with no
         * activeItemStack takes the held stack (by identity) and its full use duration; one that stopped drops it */
        lv->active_hand = active ? hand : -1;
        if (active && !lv->active_uid) {
            const ItemStack *st = entity_equipment(e, hand ? EQ_OFFHAND : EQ_MAINHAND);
            if (!stack_empty(st)) { lv->active_uid = st->uid; lv->item_in_use_count = item_use_duration(st); }
        } else if (!active && lv->active_uid) {
            lv->active_uid = 0;
            lv->item_in_use_count = 0;
        }
        return;
    }
    case 7: if (v->type == SER_FLOAT && !local) e->health = v->f; return;   /* local: SPacketUpdateHealth */
    case 8: if (v->type == SER_VARINT) lv->potion_color = v->i; return;
    case 9: if (v->type == SER_BOOL) lv->potion_ambient = v->i; return;
    case 10: if (v->type == SER_VARINT) lv->arrow_count = v->i; return;
    default: return;
    }
}

static void set_owner(Entity *e, const MetaValue *v) {
    if (v->type != SER_OPT_UUID) return;
    e->lv->has_owner = v->i;
    e->lv->owner_most = v->i ? v->most : 0;
    e->lv->owner_least = v->i ? v->least : 0;
}

/* EntityAgeable (12 baby) and its subclasses */
static void apply_ageable(Entity *e, const char *n, int index, MetaValue *v) {
    Living *lv = e->lv;
    if (index == 12) {
        if (v->type == SER_BOOL && (lv->growing_age < 0) != (v->i != 0)) ageable_set_growing_age(e, v->i ? -1 : 0);
        return;
    }
    int horse = IS(n, "horse"), chest_horse = IS(n, "donkey") || IS(n, "mule") || IS(n, "llama");
    if (horse || chest_horse || IS(n, "zombie_horse") || IS(n, "skeleton_horse")) {
        /* AbstractHorse: 13 status, 14 owner; EntityHorse: 15 variant, 16 armor; AbstractChestHorse: 15 chest;
         * EntityLlama: 16 strength, 17 carpet color, 18 variant */
        if (index == 13 && v->type == SER_BYTE) entity_set_int(e, "horse.status", v->i & 0xFF);
        else if (index == 14) set_owner(e, v);
        else if (horse && index == 15 && v->type == SER_VARINT) entity_set_int(e, "horse.variant", v->i);
        else if (horse && index == 16 && v->type == SER_VARINT) entity_set_int(e, "horse.armor", v->i);
        else if (chest_horse && index == 15 && v->type == SER_BOOL) entity_set_int(e, "horse.chest", v->i);
        else if (IS(n, "llama") && v->type == SER_VARINT) {
            if (index == 16) entity_set_int(e, "llama.strength", v->i);
            else if (index == 17) entity_set_int(e, "llama.carpet", v->i);
            else if (index == 18) entity_set_int(e, "llama.variant", v->i);
        }
        return;
    }
    if (IS(n, "pig")) {
        if (index == 13 && v->type == SER_BOOL) entity_set_int(e, "pig.saddled", v->i);
        /* EntityPig.notifyDataManagerChange(BOOST_TIME) on the client: boosting, boostTime 0, totalBoostTime */
        if (index == 14 && v->type == SER_VARINT) entity_set_int(e, "pig.total_boost_time", v->i);
        return;
    }
    if (IS(n, "rabbit")) { if (index == 13 && v->type == SER_VARINT) entity_set_int(e, "rabbit.type", v->i); return; }
    if (IS(n, "polar_bear")) { if (index == 13 && v->type == SER_BOOL) entity_set_int(e, "polar_bear.standing", v->i); return; }
    if (IS(n, "sheep")) {
        if (index == 13 && v->type == SER_BYTE) { entity_set_int(e, "sheep.color", v->i & 15); entity_set_int(e, "sheep.sheared", (v->i & 16) != 0); }
        return;
    }
    if (IS(n, "villager")) { if (index == 13 && v->type == SER_VARINT) entity_set_int(e, "villager.profession", v->i); return; }
    if (IS(n, "wolf") || IS(n, "ocelot") || IS(n, "parrot")) {
        /* EntityTameable: 13 flags (1 sitting, 2 wolf angry, 4 tamed), 14 owner */
        if (index == 13 && v->type == SER_BYTE) {
            lv->sitting = (v->i & 1) != 0;
            lv->tamed = (v->i & 4) != 0;
            if (IS(n, "wolf")) entity_set_int(e, "wolf.angry", (v->i & 2) != 0);
        } else if (index == 14) {
            set_owner(e, v);
        } else if (IS(n, "ocelot")) {
            if (index == 15 && v->type == SER_VARINT) entity_set_int(e, "cat.type", v->i);
        } else if (IS(n, "parrot")) {
            if (index == 15 && v->type == SER_VARINT) entity_set_int(e, "parrot.variant", v->i);
        } else {
            if (index == 15 && v->type == SER_FLOAT) entity_set_float(e, "wolf.data_health", v->f);
            else if (index == 16 && v->type == SER_BOOL) entity_set_int(e, "wolf.begging", v->i);
            else if (index == 17 && v->type == SER_VARINT) entity_set_int(e, "wolf.collar", 15 - (v->i & 15));   /* dye damage */
        }
    }
}

/* EntityLiving subclasses (index >= 12) */
static void apply_mob(Entity *e, int index, MetaValue *v) {
    const char *n = short_name(e);
    if (e->type && (e->type->flags & ETF_AGEABLE)) { apply_ageable(e, n, index, v); return; }
    if (IS(n, "bat")) { if (index == 12 && v->type == SER_BYTE) entity_set_int(e, "bat.hanging", v->i & 1); return; }
    if (IS(n, "villager_golem")) { if (index == 12 && v->type == SER_BYTE) entity_set_int(e, "iron_golem.player_created", v->i & 1); return; }
    if (IS(n, "snowman")) { if (index == 12 && v->type == SER_BYTE) entity_set_int(e, "snowman.pumpkin", (v->i & 0x10) != 0); return; }
    if (IS(n, "shulker")) {
        /* 12 attached face, 13 attached block pos, 14 peek tick, 15 color */
        if (index == 12 && v->type == SER_FACING) entity_set_int(e, "shulker.attach_face", v->i);
        else if (index == 13 && v->type == SER_OPT_POS) {
            /* notifyDataManagerChange(ATTACHED_BLOCK_POS): the only way a client shulker moves (audit: not read, so a
             * teleported shulker stayed where it spawned) [mobs agent] */
            if (v->i) { entity_set_int(e, "shulker.attach_x", v->x); entity_set_int(e, "shulker.attach_y", v->y); entity_set_int(e, "shulker.attach_z", v->z); }
            entity_set_int(e, "shulker.attach_present", v->i);
        }
        else if (index == 14 && v->type == SER_BYTE) entity_set_int(e, "shulker.peek", v->i);
        else if (index == 15 && v->type == SER_BYTE) entity_set_int(e, "shulker.color", v->i & 0xFF);
        return;
    }
    if (IS(n, "blaze")) { if (index == 12 && v->type == SER_BYTE) entity_set_int(e, "blaze.on_fire", v->i & 1); return; }
    if (IS(n, "creeper")) {
        if (index == 12 && v->type == SER_VARINT) entity_set_int(e, "creeper.state", v->i);
        else if (index == 13 && v->type == SER_BOOL) entity_set_int(e, "creeper.powered", v->i);
        else if (index == 14 && v->type == SER_BOOL) entity_set_int(e, "creeper.ignited", v->i);
        return;
    }
    if (IS(n, "guardian") || IS(n, "elder_guardian")) {
        if (index == 12 && v->type == SER_BOOL) entity_set_int(e, "guardian.moving", v->i);
        else if (index == 13 && v->type == SER_VARINT) entity_set_int(e, "guardian.target_id", v->i);
        return;
    }
    if (IS(n, "evocation_illager") || IS(n, "vindication_illager") || IS(n, "illusion_illager")) {
        if (index == 12 && v->type == SER_BYTE) entity_set_int(e, "illager.aggressive", v->i & 1);
        else if (index == 13 && v->type == SER_BYTE && !IS(n, "vindication_illager")) entity_set_int(e, "evoker.spell", v->i);
        return;
    }
    if (IS(n, "skeleton") || IS(n, "stray") || IS(n, "wither_skeleton")) {
        if (index == 12 && v->type == SER_BOOL) e->lv->swinging_arms = v->i;
        return;
    }
    if (IS(n, "spider") || IS(n, "cave_spider")) { if (index == 12 && v->type == SER_BYTE) entity_set_int(e, "spider.climbing", v->i & 1); return; }
    if (IS(n, "witch")) { if (index == 12 && v->type == SER_BOOL) entity_set_int(e, "witch.drinking", v->i); return; }
    if (IS(n, "zombie") || IS(n, "husk") || IS(n, "zombie_villager") || IS(n, "zombie_pigman")) {
        /* EntityZombie: 12 child, 13 villager type (unused), 14 arms raised; EntityZombieVillager: 15 converting, 16 profession */
        if (index == 12 && v->type == SER_BOOL) entity_set_int(e, "zombie.child", v->i);
        else if (index == 14 && v->type == SER_BOOL) entity_set_int(e, "zombie.arms_raised", v->i);
        else if (IS(n, "zombie_villager") && index == 15 && v->type == SER_BOOL) entity_set_int(e, "zombie.converting", v->i);
        else if (IS(n, "zombie_villager") && index == 16 && v->type == SER_VARINT) entity_set_int(e, "zombie.villager_profession", v->i);
        return;
    }
    if (IS(n, "enderman")) {
        if (index == 12 && v->type == SER_OPT_BLOCK) entity_set_int(e, "enderman.carried_state", state_key(fml_state_id_in(v->i)));
        else if (index == 13 && v->type == SER_BOOL) entity_set_int(e, "enderman.screaming", v->i);
        return;
    }
    if (IS(n, "ender_dragon")) { if (index == 12 && v->type == SER_VARINT) entity_set_int(e, "dragon.phase", v->i); return; }
    if (IS(n, "wither")) {
        if (index >= 12 && index <= 14 && v->type == SER_VARINT) {
            char key[20];
            snprintf(key, sizeof key, "wither.target%d", index - 12);
            entity_set_int(e, key, v->i);
        } else if (index == 15 && v->type == SER_VARINT) {
            entity_set_int(e, "wither.invulnerable", v->i);
        }
        return;
    }
    if (IS(n, "ghast")) { if (index == 12 && v->type == SER_BOOL) entity_set_int(e, "ghast.attacking", v->i); return; }
    if (IS(n, "slime") || IS(n, "magma_cube")) { if (index == 12 && v->type == SER_VARINT) entity_set_int(e, "slime.size", v->i); return; }
    if (IS(n, "vex")) { if (index == 12 && v->type == SER_BYTE) entity_set_int(e, "vex.charging", v->i & 1); return; }
}

static void apply_living(Entity *e, int index, MetaValue *v, int local) {
    if (index <= 10) { apply_living_base(e, index, v, local); return; }
    Living *lv = e->lv;
    if (e->kind == ENT_PLAYER) {
        /* EntityPlayer: 11 absorption, 12 score, 13 skin parts, 14 main hand, 15 / 16 shoulder entities */
        /* rendering (rnd): PLAYER_MODEL_FLAG for RenderPlayer.setModelVisibilities, the local player's included (its
         * own client settings, echoed back by the server) */
        if (index == 13 && v->type == SER_BYTE) { e->model_parts = v->i & 0xFF; e->model_parts_set = 1; }
        if ((index == 15 || index == 16) && v->type == SER_NBT) {
            /* LEFT_SHOULDER_ENTITY / RIGHT_SHOULDER_ENTITY, the local player's too (LayerEntityOnShoulder draws them;
             * an empty compound is a free shoulder) */
            Nbt **slot = &lv->shoulder[index - 15];
            nbt_free(*slot);
            *slot = v->nbt && v->nbt->count > 0 ? v->nbt : NULL;
            if (!*slot) nbt_free(v->nbt);
            v->nbt = NULL;
            return;
        }
        /* ABSORPTION and PLAYER_SCORE are the server's for the local EntityPlayerSP too: getAbsorptionAmount (the
         * golden hearts) and getScore (GuiGameOver) read the data manager, and the client never predicts either
         * (onNewPotionEffect applies absorption only when !world.isRemote) */
        if (index == 11 && v->type == SER_FLOAT) { lv->absorption_amount = v->f; return; }
        if (index == 12 && v->type == SER_VARINT) { if (e->player) e->player->score = v->i; return; }
        if (local) return;
        if (index == 14 && v->type == SER_BYTE) lv->left_handed = v->i == 0;
        return;
    }
    const char *n = short_name(e);
    if (IS(n, "armor_stand")) {
        /* 11 status (1 small, 4 arms, 8 no base plate, 16 marker), 12..17 head/body/left arm/right arm/left leg/right leg */
        static const char *const PARTS[6] = {"head", "body", "left_arm", "right_arm", "left_leg", "right_leg"};
        if (index == 11 && v->type == SER_BYTE) {
            entity_set_int(e, "armor_stand.small", (v->i & 1) != 0);
            entity_set_int(e, "armor_stand.show_arms", (v->i & 4) != 0);
            entity_set_int(e, "armor_stand.no_baseplate", (v->i & 8) != 0);
            entity_set_int(e, "armor_stand.marker", (v->i & 16) != 0);
        } else if (index >= 12 && index <= 17 && v->type == SER_ROTATIONS) {
            char key[48];
            for (int a = 0; a < 3; a++) {
                snprintf(key, sizeof key, "armor_stand.%s.%c", PARTS[index - 12], "xyz"[a]);
                entity_set_float(e, key, v->rot[a]);
            }
        }
        return;
    }
    if (!lv->is_mob) return;
    if (index == 11) {
        /* EntityLiving AI flags: 1 no AI, 2 left handed */
        if (v->type == SER_BYTE) { lv->no_ai = (v->i & 1) != 0; lv->left_handed = (v->i & 2) != 0; }
        return;
    }
    apply_mob(e, index, v);
}

/* non-living entities */
static void apply_object(Entity *e, int index, MetaValue *v) {
    const char *n = short_name(e);
    if (e->kind == ENT_ITEM) {
        if (index == 6 && v->type == SER_ITEM) { stack_free(&e->item); e->item = v->stack; memset(&v->stack, 0, sizeof v->stack); }
        return;
    }
    if (e->kind == ENT_ARROW) {
        if (index == 6 && v->type == SER_BYTE) entity_set_int(e, "arrow.critical", v->i & 1);
        else if (index == 7 && v->type == SER_VARINT && IS(n, "arrow")) entity_set_int(e, "arrow.color", v->i);
        return;
    }
    if (e->kind == ENT_TNT) { if (index == 6 && v->type == SER_VARINT) e->fuse = v->i; return; }
    if (IS(n, "potion")) { if (index == 6) give_stack(e, "thrown.item", v); return; }
    if (IS(n, "fishing_bobber")) { if (index == 6 && v->type == SER_VARINT) entity_set_int(e, "fishing_hook.caught_id", v->i - 1); return; }
    if (IS(n, "wither_skull")) { if (index == 6 && v->type == SER_BOOL) entity_set_int(e, "wither_skull.invulnerable", v->i); return; }
    if (IS(n, "fireworks_rocket")) {
        /* 7: BOOSTED_ENTITY_ID, the elytra flier the rocket pushes (EntityFireworkRocket.onUpdate does the push on the
         * client too, and the client's push is the one that moves the client's own player) */
        if (index == 6) give_stack(e, "firework.item", v);
        else if (index == 7 && v->type == SER_VARINT) entity_set_int(e, "firework.boosted_id", v->i);
        return;
    }
    if (IS(n, "item_frame")) {
        if (index == 6) give_stack(e, "item_frame.item", v);
        else if (index == 7 && v->type == SER_VARINT) entity_set_int(e, "item_frame.rotation", v->i);
        return;
    }
    if (IS(n, "ender_crystal")) { if (index == 7 && v->type == SER_BOOL) entity_set_int(e, "end_crystal.show_bottom", v->i); return; }
    if (IS(n, "area_effect_cloud")) {
        /* EntityAreaEffectCloud: 6 RADIUS, 7 COLOR, 8 IGNORE_RADIUS, 9 PARTICLE, 10 / 11 its arguments - what the
         * client's onUpdate draws its particles from */
        if (index == 6 && v->type == SER_FLOAT) entity_set_float(e, "cloud.radius", v->f);
        else if (index == 7 && v->type == SER_VARINT) entity_set_int(e, "cloud.color", v->i);
        else if (index == 8 && v->type == SER_BOOL) entity_set_int(e, "cloud.waiting", v->i);
        else if (index == 9 && v->type == SER_VARINT) entity_set_int(e, "cloud.particle", v->i);
        else if (index == 10 && v->type == SER_VARINT) entity_set_int(e, "cloud.particle_p1", v->i);
        else if (index == 11 && v->type == SER_VARINT) entity_set_int(e, "cloud.particle_p2", v->i);
        return;
    }
    if (IS(n, "boat")) {
        /* 6 time since hit, 7 forward direction, 8 damage, 9 type, 10 / 11 paddles */
        switch (index) {
        case 6: if (v->type == SER_VARINT) entity_set_int(e, "boat.time_since_hit", v->i); break;
        case 7: if (v->type == SER_VARINT) entity_set_int(e, "boat.forward_direction", v->i); break;
        case 8: if (v->type == SER_FLOAT) entity_set_float(e, "boat.damage", v->f); break;
        case 9: if (v->type == SER_VARINT) entity_set_int(e, "boat.type", v->i); break;
        case 10: if (v->type == SER_BOOL) entity_set_int(e, "boat.paddle_left_moving", v->i); break;
        case 11: if (v->type == SER_BOOL) entity_set_int(e, "boat.paddle_right_moving", v->i); break;
        default: break;
        }
        return;
    }
    if (e->kind == ENT_VEHICLE) {
        /* EntityMinecart: 6 rolling amplitude, 7 rolling direction, 8 damage, 9 display tile, 10 offset, 11 show block;
         * furnace 12 powered; command block 12 command, 13 last output */
        switch (index) {
        case 6: if (v->type == SER_VARINT) entity_set_int(e, "minecart.rolling_amplitude", v->i); break;
        case 7: if (v->type == SER_VARINT) entity_set_int(e, "minecart.rolling_direction", v->i); break;
        case 8: if (v->type == SER_FLOAT) entity_set_float(e, "minecart.damage", v->f); break;
        case 9: if (v->type == SER_VARINT) entity_set_int(e, "minecart.display_state", state_key(fml_state_id_in(v->i))); break;
        case 10: if (v->type == SER_VARINT) entity_set_int(e, "minecart.display_offset", v->i); break;
        case 11: if (v->type == SER_BOOL) entity_set_int(e, "minecart.custom_display", v->i); break;
        case 12: if (v->type == SER_BOOL && IS(n, "furnace_minecart")) entity_set_int(e, "minecart.powered", v->i); break;
        default: break;
        }
        return;
    }
}

void entity_apply_metadata(Entity *e, int index, int type, const uint8_t *data, size_t len) {
    if (!e || !data || index < 0) return;
    PRead r;
    pr_init(&r, data, len);
    MetaValue v;
    if (read_value(&v, type, &r)) {
        int local = e->player != NULL;   /* the local EntityPlayerSP: client-predicted state is not overwritten */
        if (index <= 5) apply_entity(e, index, &v, local);
        else if (e->lv) apply_living(e, index, &v, local);
        else if (e->type && !(e->type->flags & ETF_UNKNOWN)) apply_object(e, index, &v);
    }
    free(v.s);
    stack_free(&v.stack);
    nbt_free(v.nbt);
}

/* ------------------------------------------------------------------ positions */
/* Entity.canPassengerSteer on the client: getControllingPassenger (the first passenger of a boat, a pig or an
 * AbstractHorse; null for every other entity) is the local EntityPlayerSP, whose isUser() is true. */
int entity_net_can_passenger_steer(const Entity *e) {
    if (!e || e->passenger_count <= 0 || !e->passengers[0] || !e->passengers[0]->player) return 0;
    const char *n = short_name(e);
    return IS(n, "boat") || IS(n, "pig") || IS(n, "horse") || IS(n, "donkey") || IS(n, "mule") || IS(n, "llama") ||
           IS(n, "zombie_horse") || IS(n, "skeleton_horse");
}

static int64_t fixed_pos(double v) { return (int64_t)floor(v * 4096.0); }   /* EntityTracker.getPositionLong */

void entity_net_set_server_pos(Entity *e, double x, double y, double z) {
    if (!e) return;
    e->server_pos_x = fixed_pos(x);
    e->server_pos_y = fixed_pos(y);
    e->server_pos_z = fixed_pos(z);
}

/* portal.h: the server moved this entity through a portal - carry the client's copy through the same one before it
 * is put or interpolated there (portal.c; NULL until the first portal set) */
void (*g_portal_remote_move_hook)(Entity *e, double x, double y, double z);

void entity_net_set_position_direct(Entity *e, double x, double y, double z, float yaw, float pitch, int increments) {
    if (!e) return;
    int steps;
    if (g_portal_remote_move_hook) g_portal_remote_move_hook(e, x, y, z);
    if (e->kind == ENT_HANGING) return;                            /* EntityPainting / item frames stay on their block */
    if (e->lv || e->kind == ENT_PLAYER) {
        if (entity_is_type(e, "shulker")) { e->interp_steps = 0; return; }   /* EntityShulker ignores moves */
        steps = increments;                                        /* EntityLivingBase / EntityOtherPlayerMP */
    } else if (e->kind == ENT_VEHICLE) {
        steps = entity_is_type(e, "boat") ? 10 : increments + 2;   /* EntityBoat.lerpSteps / EntityMinecart.turnProgress */
    } else {
        entity_set_position(e, x, y, z);                           /* Entity.setPositionAndRotationDirect */
        e->rotationYaw = fmodf(yaw, 360.0f);
        e->rotationPitch = fmodf(pitch, 360.0f);
        return;
    }
    e->interp_x = x; e->interp_y = y; e->interp_z = z;
    e->interp_yaw = yaw; e->interp_pitch = pitch;
    e->interp_steps = steps;
}

void entity_net_move_relative(Entity *e, int dx, int dy, int dz, int rotating, float yaw, float pitch, int on_ground) {
    if (!e) return;
    e->server_pos_x += dx;
    e->server_pos_y += dy;
    e->server_pos_z += dz;
    if (entity_net_can_passenger_steer(e)) return;   /* the vehicle this client drives keeps its own position */
    double x = (double)e->server_pos_x / 4096.0, y = (double)e->server_pos_y / 4096.0, z = (double)e->server_pos_z / 4096.0;
    entity_net_set_position_direct(e, x, y, z, rotating ? yaw : e->rotationYaw, rotating ? pitch : e->rotationPitch, 3);
    e->onGround = on_ground;
}

void entity_net_teleport(Entity *e, double x, double y, double z, float yaw, float pitch, int on_ground) {
    if (!e) return;
    entity_net_set_server_pos(e, x, y, z);
    if (entity_net_can_passenger_steer(e)) return;
    if (fabs(e->posX - x) >= 0.03125 || fabs(e->posY - y) >= 0.015625 || fabs(e->posZ - z) >= 0.03125)
        entity_net_set_position_direct(e, x, y, z, yaw, pitch, 3);
    else
        entity_net_set_position_direct(e, e->posX, e->posY, e->posZ, yaw, pitch, 0);
    e->onGround = on_ground;
}

void entity_net_init_hanging(Entity *e, int x, int y, int z, int facing, const char *motive) {
    if (!e || !e->type || e->kind != ENT_HANGING) return;
    const EntityVT *vt = entity_vt(e);
    if (!vt->read_nbt) return;
    /* same fields as EntityHanging.readEntityFromNBT: sets the hanging position, facing and bounding box */
    entity_set_position(e, x + 0.5, y + 0.5, z + 0.5);
    Nbt *t = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_int(t, TAG_INT, "TileX", x);
    nbt_set_int(t, TAG_INT, "TileY", y);
    nbt_set_int(t, TAG_INT, "TileZ", z);
    nbt_set_int(t, TAG_BYTE, "Facing", facing & 3);
    if (motive) nbt_set_string(t, "Motive", motive);
    vt->read_nbt(e, t);
    nbt_free(t);
    e->prevPosX = e->lastTickPosX = e->posX;
    e->prevPosY = e->lastTickPosY = e->posY;
    e->prevPosZ = e->lastTickPosZ = e->posZ;
    e->prevRotationYaw = e->rotationYaw;
    entity_net_set_server_pos(e, e->posX, e->posY, e->posZ);
}

/* ------------------------------------------------------------------ client-side update */
static void set_rotation(Entity *e, float yaw, float pitch) {
    e->rotationYaw = fmodf(yaw, 360.0f);
    e->rotationPitch = fmodf(pitch, 360.0f);
}

/* one interpolation step toward the packet position (EntityLivingBase.onLivingUpdate, EntityBoat.tickLerp,
 * EntityMinecart.onUpdate client branch); returns 0 when there is nothing to interpolate */
static int interpolate(Entity *e) {
    if (e->interp_steps <= 0) return 0;
    double n = (double)e->interp_steps;
    double x = e->posX + (e->interp_x - e->posX) / n;
    double y = e->posY + (e->interp_y - e->posY) / n;
    double z = e->posZ + (e->interp_z - e->posZ) / n;
    double dyaw = wrapd((double)e->interp_yaw - (double)e->rotationYaw);
    float yaw = (float)((double)e->rotationYaw + dyaw / n);
    float pitch = (float)((double)e->rotationPitch + ((double)e->interp_pitch - (double)e->rotationPitch) / n);
    e->interp_steps--;
    entity_set_position(e, x, y, z);
    set_rotation(e, yaw, pitch);
    return 1;
}

/* EntityLivingBase.updateDistance (non-EntityLiving: players, armor stands) */
static float update_distance(Entity *e, float f, float f2) {
    float f3 = wrapf(f - e->renderYawOffset);
    e->renderYawOffset += f3 * 0.3f;
    float f4 = wrapf(e->rotationYaw - e->renderYawOffset);
    int back = f4 < -90.0f || f4 >= 90.0f;
    if (f4 < -75.0f) f4 = -75.0f;
    if (f4 >= 75.0f) f4 = 75.0f;
    e->renderYawOffset = e->rotationYaw - f4;
    if (f4 * f4 > 2500.0f) e->renderYawOffset += f4 * 0.2f;
    if (back) f2 *= -1.0f;
    return f2;
}

static void wrap_prev(float cur, float *prev) {
    while (cur - *prev < -180.0f) *prev -= 360.0f;
    while (cur - *prev >= 180.0f) *prev += 360.0f;
}

/* Entity.onEntityUpdate -> handleWaterMovement on the client: inWater (squids, guardians and wet wolves animate by
 * it), the flow push, and on the way in (not on the first update) doWaterSplashEffect - the bubbles and splash this
 * client's world draws from the copy's own Random (its Entity.playSound is silent here). fire is not reset: on a
 * client copy it stands for the server's burning flag (apply_entity), which is vanilla's getFlag(0) and stays set
 * until the server clears it. */
static int not_first_update(const Entity *e) { return e->ticksExisted > 1 || e->first_update_done; }   /* !firstUpdate */
static void client_water_movement(Entity *e) {
    if (!e->world) return;
    if (e->riding && e->riding->type && e->riding->kind == ENT_VEHICLE && entity_is_type(e->riding, "boat")) {
        e->inWater = 0;
        return;
    }
    AABB bb = aabb_grow(aabb_grow(e->bb, 0.0, -0.4f, 0.0), -0.001, -0.001, -0.001);
    if (entity_material_acceleration(e->world, bb, &MAT_WATER, e)) {
        if (!e->inWater && not_first_update(e)) entity_do_water_splash(e);
        e->fallDistance = 0.0f;
        e->inWater = 1;
    } else {
        e->inWater = 0;
    }
}

/* Entity.onEntityUpdate with world.isRemote, for the entities whose whole onUpdate the client runs: no portal logic,
 * no damage, the running particles while the server says it sprints, the flow of water and its splash (as above),
 * and an entity below y -64 removed (outOfWorld). fire is the server's burning flag here, see above. */
void entity_client_base_update(Entity *e) {
    if (e->riding && e->riding->isDead) entity_dismount(e);
    if (e->ride_cooldown > 0) e->ride_cooldown--;
    e->prevDistanceWalkedModified = e->distanceWalkedModified;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    e->prevRotationPitch = e->rotationPitch; e->prevRotationYaw = e->rotationYaw;
    if (e->sprinting && !e->inWater) entity_create_running_particles(e);   /* spawnRunningParticles */
    entity_client_water_movement(e);
    if (e->posY < -64.0) e->isDead = 1;
    e->first_update_done = 1;
}

/* handleWaterMovement on a client copy: EntityItem's takes its whole box and sets inWater, EntityXPOrb's only
 * pushes; the rest as above */
void entity_client_water_movement(Entity *e) {
    if (!e->world) return;
    if (e->kind == ENT_XP_ORB) { entity_material_acceleration(e->world, e->bb, &MAT_WATER, e); return; }
    if (e->kind == ENT_ITEM) {
        if (entity_material_acceleration(e->world, e->bb, &MAT_WATER, e)) {
            if (!e->inWater && not_first_update(e)) entity_do_water_splash(e);
            e->inWater = 1;
        } else {
            e->inWater = 0;
        }
        return;
    }
    client_water_movement(e);
}

/* EntityItem.onUpdate with world.isRemote: gravity, no pushOutOfBlocks (noClip false), the move, the lava hop from
 * the item's own Random, the friction of the block underneath (ice slides), the bounce, the age and the flow */
static void client_item_tick(Entity *e) {
    World *w = e->world;
    if (stack_empty(&e->item)) { e->isDead = 1; return; }
    entity_client_base_update(e);
    if (e->pickupDelay > 0 && e->pickupDelay != 32767) e->pickupDelay--;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    if (!e->no_gravity) e->motionY -= g_portal_gravity_hook ? (double)0.04f * g_portal_gravity_hook(e) : (double)0.04f;
    e->noClip = 0;
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    int moved = (int)e->prevPosX != (int)e->posX || (int)e->prevPosY != (int)e->posY || (int)e->prevPosZ != (int)e->posZ;
    if ((moved || e->ticksExisted % 25 == 0) &&
        blk_material(world_get_state(w, floor_i(e->posX), floor_i(e->posY), floor_i(e->posZ))) == &MAT_LAVA) {
        e->motionY = (double)0.2f;
        e->motionX = (double)(jr_float_diff(&e->rand) * 0.2f);
        e->motionZ = (double)(jr_float_diff(&e->rand) * 0.2f);
        (void)jr_next_float(&e->rand);   /* the burn sound's pitch: Entity.playSound is silent on a client */
    }
    float slip = 0.98f;
    if (e->onGround) slip = bs_block(world_get_state(w, floor_i(e->posX), floor_i(e->bb.minY) - 1, floor_i(e->posZ)))->slipperiness * 0.98f;
    e->motionX *= (double)slip;
    e->motionY *= (double)0.98f;
    e->motionZ *= (double)slip;
    if (e->onGround) e->motionY *= -0.5;
    if (e->age != -32768) e->age++;
    entity_client_water_movement(e);
}

/* EntityVT.client_tick of a vanilla type (a Forge class's own client half runs through the mod hooks instead) */
static void run_client_tick(Entity *e) {
    if (e->isDead || !e->type || (e->type->flags & (ETF_UNKNOWN | ETF_JAVA | ETF_SIM))) return;
    const EntityVT *vt = entity_vt(e);
    if (vt->client_tick) vt->client_tick(e);
}

/* EntityLivingBase.updateActiveHand on a client's copy of another player (or any living entity the server says is
 * using its hand): the crumbs and sips of the last 25 ticks, every fourth one (updateItemUse, item_use.c, from the
 * copy's own Random), before the count goes down */
/* EntityLivingBase.onUpdate / EntityOtherPlayerMP.onUpdate with isServerWorld() == false */
static void tick_living(Entity *e) {
    Living *lv = e->lv;
    const EntityVT *vt = entity_vt(e);
    /* Entity.onEntityUpdate */
    e->prevDistanceWalkedModified = e->distanceWalkedModified;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    e->prevRotationPitch = e->rotationPitch;
    e->prevRotationYaw = e->rotationYaw;
    if (e->sprinting && !e->inWater) entity_create_running_particles(e);   /* spawnRunningParticles */
    client_water_movement(e);
    e->first_update_done = 1;
    /* EntityLivingBase.onEntityUpdate, client parts */
    living_client_air_update(e);
    e->prevSwingProgress = e->swingProgress;
    e->prevCameraPitch = e->cameraPitch;
    if (e->hurtTime > 0) e->hurtTime--;
    if (e->hurtResistantTime > 0) e->hurtResistantTime--;
    potion_tick_effects(e);   /* updatePotionEffects: the copy's durations and the swirl (potion.c) */
    if (e->health <= 0.0f) {
        /* onDeathUpdate: the client removes the corpse after 20 ticks too, with the twenty puffs of smoke (the dragon
         * has its own, dragon_fight_client_living_update, and waits for the server) */
        if (++e->deathTime >= 20 && !entity_is_type(e, "ender_dragon") && !e->isDead) {
            e->isDead = 1;
            living_death_poof(e);
        }
    }
    lv->prev_moved_distance = lv->moved_distance;
    e->prevRenderYawOffset = e->renderYawOffset;
    e->prevRotationYawHead = e->rotationYawHead;
    /* EntityLivingBase.onUpdate: active item countdown, stuck arrows */
    living_update_active_hand(e);
    if (lv->arrow_count > 0) {
        if (lv->arrow_hit_timer <= 0) lv->arrow_hit_timer = 20 * (30 - lv->arrow_count);
        if (--lv->arrow_hit_timer <= 0) lv->arrow_count--;
    }
    /* onLivingUpdate: interpolation instead of AI + travel, except for the mount this client steers
     * (newPosRotationIncrements is ignored while canPassengerSteer(), and travel() moves it with the rider's input) */
    int steer = entity_net_can_passenger_steer(e);
    if (e->jumpTicks > 0) e->jumpTicks--;
    if (steer || !interpolate(e)) { e->motionX *= 0.98; e->motionY *= 0.98; e->motionZ *= 0.98; }
    if (fabs(e->motionX) < 0.003) e->motionX = 0.0;
    if (fabs(e->motionY) < 0.003) e->motionY = 0.0;
    if (fabs(e->motionZ) < 0.003) e->motionZ = 0.0;
    if (vt->swing_progress) vt->swing_progress(e);
    if (steer && vt->travel) {
        /* AbstractHorse.travel / EntityPig.travel with canPassengerSteer(): full movement, limb swing included */
        e->moveStrafing *= 0.98f;
        e->moveForward *= 0.98f;
        vt->travel(e, e->moveStrafing, e->moveVertical, e->moveForward);
    } else {
    /* travel(): limb swing is updated on both sides */
    e->prevLimbSwingAmount = e->limbSwingAmount;
    {
        double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
        double dy = e->type && (e->type->flags & ETF_FLYING) ? e->posY - e->prevPosY : 0.0;
        float f = (float)sqrt(dx * dx + dy * dy + dz * dz) * 4.0f;
        if (f > 1.0f) f = 1.0f;
        e->limbSwingAmount += (f - e->limbSwingAmount) * 0.4f;
        e->limbSwing += e->limbSwingAmount;
    }
    }
    ageable_client_update(e);   /* EntityAgeable / EntityAnimal.onLivingUpdate's client half, after their super */
    run_client_tick(e);   /* the type's onLivingUpdate / onUpdate, client half */
    /* body yaw (EntityLivingBase.onUpdate) */
    double dx = e->posX - e->prevPosX, dz = e->posZ - e->prevPosZ;
    float f = (float)(dx * dx + dz * dz);
    float f2 = e->renderYawOffset, f3 = 0.0f, f4 = 0.0f;
    lv->prev_on_ground_speed_factor = lv->on_ground_speed_factor;
    if (f > 0.0025000002f) {
        f4 = 1.0f;
        f3 = (float)sqrt(f) * 3.0f;
        float f5 = (float)mh_atan2(dz, dx) * 57.295776f - 90.0f;   /* MathHelper.atan2's table, as the server's */
        float f6 = absf(wrapf(e->rotationYaw) - f5);
        f2 = 95.0f < f6 && f6 < 265.0f ? f5 - 180.0f : f5;
    }
    if (e->swingProgress > 0.0f) f2 = e->rotationYaw;
    if (!e->onGround) f4 = 0.0f;
    lv->on_ground_speed_factor += (f4 - lv->on_ground_speed_factor) * 0.3f;
    if (lv->is_mob && vt->body_helper) vt->body_helper(e);   /* EntityLiving.updateDistance -> EntityBodyHelper */
    else f3 = update_distance(e, f2, f3);
    wrap_prev(e->rotationYaw, &e->prevRotationYaw);
    wrap_prev(e->renderYawOffset, &e->prevRenderYawOffset);
    wrap_prev(e->rotationPitch, &e->prevRotationPitch);
    wrap_prev(e->rotationYawHead, &e->prevRotationYawHead);
    lv->moved_distance += f3;
    entity_count_elytra_ticks(e);                           /* ticksElytraFlying (ModelBiped's gliding pose) */
    if (e->kind == ENT_PLAYER) entity_player_update_size(e);   /* EntityOtherPlayerMP -> EntityPlayer.updateSize */
}

/* EntityFallingBlock.onUpdate with world.isRemote: gravity, the move and the drag (the landing is the server's) */
static void client_falling_block_tick(Entity *e) {
    e->fuse++;                                            /* fallTime */
    if (!e->no_gravity) e->motionY -= 0.03999999910593033;
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    e->motionX *= 0.9800000190734863;
    e->motionY *= 0.9800000190734863;
    e->motionZ *= 0.9800000190734863;
}

/* EntityTNTPrimed.onUpdate with world.isRemote: gravity, the move, the drag, the ground's friction and bounce, then
 * the fuse; at 0 the client's copy is gone (the explosion is the server's), before that the water's flow and the
 * fuse's smoke puff, which only a client's world draws */
static void client_tnt_tick(Entity *e) {
    if (!e->no_gravity) e->motionY -= 0.03999999910593033;
    entity_move(e, 0, e->motionX, e->motionY, e->motionZ);
    e->motionX *= 0.9800000190734863;
    e->motionY *= 0.9800000190734863;
    e->motionZ *= 0.9800000190734863;
    if (e->onGround) {
        e->motionX *= 0.699999988079071;
        e->motionZ *= 0.699999988079071;
        e->motionY *= -0.5;
    }
    if (--e->fuse <= 0) e->isDead = 1;
    else {
        client_water_movement(e);
        world_spawn_particle(e->world, PT_SMOKE_NORMAL, e->posX, e->posY + 0.5, e->posZ, 0.0, 0.0, 0.0, 0);
    }
}

/* the facing EntityThrowable / EntityLlamaSpit / EntityEnderEye take from their motion each tick: the target angles,
 * the previous ones wrapped to within 180 degrees of them, then a fifth of the way there */
static void face_motion_smoothed(Entity *e) {
    float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    e->rotationYaw = (float)(mh_atan2(e->motionX, e->motionZ) * 57.2957763671875);
    e->rotationPitch = (float)(mh_atan2(e->motionY, (double)f) * 57.2957763671875);
    while (e->rotationPitch - e->prevRotationPitch < -180.0f) e->prevRotationPitch -= 360.0f;
    while (e->rotationPitch - e->prevRotationPitch >= 180.0f) e->prevRotationPitch += 360.0f;
    while (e->rotationYaw - e->prevRotationYaw < -180.0f) e->prevRotationYaw -= 360.0f;
    while (e->rotationYaw - e->prevRotationYaw >= 180.0f) e->prevRotationYaw += 360.0f;
    e->rotationPitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * 0.2f;
    e->rotationYaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * 0.2f;
}

/* ProjectileHelper.rotateTowardsMovement(entity, 0.5) */
static void rotate_towards_movement_half(Entity *e) {
    float f = (float)sqrt(e->motionX * e->motionX + e->motionZ * e->motionZ);
    e->rotationYaw = (float)(mh_atan2(e->motionZ, e->motionX) * 57.2957763671875) + 90.0f;
    e->rotationPitch = (float)(mh_atan2((double)f, e->motionY) * 57.2957763671875) - 90.0f;
    while (e->rotationPitch - e->prevRotationPitch < -180.0f) e->prevRotationPitch -= 360.0f;
    while (e->rotationPitch - e->prevRotationPitch >= 180.0f) e->prevRotationPitch += 360.0f;
    while (e->rotationYaw - e->prevRotationYaw < -180.0f) e->prevRotationYaw -= 360.0f;
    while (e->rotationYaw - e->prevRotationYaw >= 180.0f) e->prevRotationYaw += 360.0f;
    e->rotationPitch = e->prevRotationPitch + (e->rotationPitch - e->prevRotationPitch) * 0.5f;
    e->rotationYaw = e->prevRotationYaw + (e->rotationYaw - e->prevRotationYaw) * 0.5f;
}

/* The client's copy of a thrown or launched projectile runs the same onUpdate as the server's, and nothing it hits
 * stops it: onImpact / onHit do their work behind !world.isRemote, and the server removes the projectile. What is
 * left is the flight itself. EntityThrowable (snowball, egg, ender pearl, splash potion, bottle o' enchanting): the
 * water's flow, the ray trace (an ender pearl's portal burst), the move, the facing, a drag of 0.99 (0.8 in water,
 * with bubbles) and its gravity. EntityLlamaSpit: gone once there is no air at all in its box (isMaterialInBB) or it
 * is in water, else a drag of 0.99 and gravity 0.06. EntityShulkerBullet: the move, rotateTowardsMovement and its
 * END_ROD trail (the steering and the gravity are the server's). EntityEnderEye: the move, the facing and its trail.
 * The particles are this copy's own, from its own Random. */
static void tick_projectile(Entity *e, const char *n) {
    if (IS(n, "shulker_bullet")) {
        entity_client_base_update(e);
        entity_set_position(e, e->posX + e->motionX, e->posY + e->motionY, e->posZ + e->motionZ);
        rotate_towards_movement_half(e);
        /* world.isRemote: the END_ROD trail behind it */
        world_spawn_particle(e->world, PT_END_ROD, e->posX - e->motionX, e->posY - e->motionY + 0.15, e->posZ - e->motionZ, 0, 0, 0, 0);
        return;
    }
    if (IS(n, "eye_of_ender_signal")) {
        entity_client_base_update(e);
        e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;   /* no setPosition on a client */
        face_motion_smoothed(e);
        ender_eye_trail(e);
        return;
    }
    if (IS(n, "llama_spit")) {
        entity_client_base_update(e);
        e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
        face_motion_smoothed(e);
        if (!world_is_material_in_bb(e->world, e->bb, &MAT_AIR) || e->inWater) { e->isDead = 1; return; }
        e->motionX *= 0.9900000095367432; e->motionY *= 0.9900000095367432; e->motionZ *= 0.9900000095367432;
        if (!e->no_gravity) e->motionY -= 0.05999999865889549;
        entity_set_position(e, e->posX, e->posY, e->posZ);
        return;
    }
    /* EntityThrowable */
    e->lastTickPosX = e->posX; e->lastTickPosY = e->posY; e->lastTickPosZ = e->posZ;
    entity_client_base_update(e);
    throwable_client_impact(e);   /* the ray trace; only an ender pearl's onImpact shows anything here */
    if (e->isDead) return;
    e->posX += e->motionX; e->posY += e->motionY; e->posZ += e->motionZ;
    face_motion_smoothed(e);
    float f1 = 0.99f;
    if (e->inWater) {   /* isInWater: four bubbles behind it, from both sides' copies */
        for (int j = 0; j < 4; j++)
            world_spawn_particle(e->world, PT_WATER_BUBBLE, e->posX - e->motionX * 0.25, e->posY - e->motionY * 0.25, e->posZ - e->motionZ * 0.25,
                                 e->motionX, e->motionY, e->motionZ, 0);
        f1 = 0.8f;
    }
    float f2 = IS(n, "potion") ? 0.05f : IS(n, "xp_bottle") ? 0.07f : 0.03f;   /* getGravityVelocity */
    e->motionX *= (double)f1; e->motionY *= (double)f1; e->motionZ *= (double)f1;
    if (!e->no_gravity) e->motionY -= (double)f2;
    entity_set_position(e, e->posX, e->posY, e->posZ);
}

static void tick_vehicle(Entity *e, const char *n) {
    const EntityVT *vt = entity_vt(e);
    int iv;
    float fv;
    if (IS(n, "boat") && entity_net_can_passenger_steer(e) && vt->tick) {
        /* EntityBoat.onUpdate with canPassengerSteer() on the client: the full boat physics with the rider's input
         * (controlBoat), then CPacketSteerBoat with the two paddle states. The packet goes out before the move in
         * vanilla; nothing between them changes the paddle states, so sending after the tick is the same packet. */
        vt->tick(e);
        net_send_steer_boat(vt->get_int && vt->get_int(e, "boat.paddle_left_moving", &iv) && iv,
                            vt->get_int && vt->get_int(e, "boat.paddle_right_moving", &iv) && iv);
        return;
    }
    if (IS(n, "boat")) {
        /* EntityBoat.onUpdate client parts: hit wobble decay, paddle animation, lerp */
        if (vt->get_int && vt->get_int(e, "boat.time_since_hit", &iv) && iv > 0) entity_set_int(e, "boat.time_since_hit", iv - 1);
        if (vt->get_float && vt->get_float(e, "boat.damage", &fv) && fv > 0.0f) entity_set_float(e, "boat.damage", fv - 1.0f);
        client_water_movement(e);   /* super.onUpdate -> handleWaterMovement: inWater and the splash on the way in */
        static const char *const MOVING[2] = {"boat.paddle_left_moving", "boat.paddle_right_moving"};
        static const char *const PADDLE[2] = {"boat.paddle_left", "boat.paddle_right"};
        for (int i = 0; i < 2; i++) {
            int moving = vt->get_int && vt->get_int(e, MOVING[i], &iv) && iv;
            float p = 0.0f;
            if (vt->get_float) vt->get_float(e, PADDLE[i], &p);
            entity_set_float(e, PADDLE[i], moving ? (float)((double)p + 0.39269908169872414) : 0.0f);
        }
        interpolate(e);
        return;
    }
    /* EntityMinecart.onUpdate client branch */
    if (vt->get_int && vt->get_int(e, "minecart.rolling_amplitude", &iv) && iv > 0) entity_set_int(e, "minecart.rolling_amplitude", iv - 1);
    if (vt->get_float && vt->get_float(e, "minecart.damage", &fv) && fv > 0.0f) entity_set_float(e, "minecart.damage", fv - 1.0f);
    if (!interpolate(e)) {
        entity_set_position(e, e->posX, e->posY, e->posZ);
        set_rotation(e, e->rotationYaw, e->rotationPitch);
    }
}

static void tick_object(Entity *e) {
    const char *n = short_name(e);
    e->prevDistanceWalkedModified = e->distanceWalkedModified;
    e->prevPosX = e->posX; e->prevPosY = e->posY; e->prevPosZ = e->posZ;
    e->prevRotationPitch = e->rotationPitch;
    e->prevRotationYaw = e->rotationYaw;
    run_client_tick(e);   /* the type's onUpdate, client half (crystal spin, arrow shake, orb colour, TNT cart fuse) */
    switch (e->kind) {
    case ENT_VEHICLE: tick_vehicle(e, n); break;
    case ENT_ITEM: client_item_tick(e); break;
    case ENT_XP_ORB: break;   /* its client_tick is the whole EntityXPOrb.onUpdate (mobs_misc.c) */
    case ENT_FALLING_BLOCK: client_falling_block_tick(e); break;
    case ENT_TNT: client_tnt_tick(e); break;
    case ENT_ARROW: break;    /* its client_tick is the whole EntityArrow.onUpdate (projectiles.c) */
    case ENT_PROJECTILE:
        if (IS(n, "fireball") || IS(n, "small_fireball") || IS(n, "dragon_fireball") || IS(n, "wither_skull"))
            projectile_fireball_client_tick(e);   /* EntityFireball.onUpdate: acceleration, drag, trail */
        else if (IS(n, "fireworks_rocket")) {
            const EntityVT *vt = entity_vt(e);
            if (vt->tick) vt->tick(e);   /* EntityFireworkRocket.onUpdate: the climb or the boost, the sparks */
        }
        else if (!IS(n, "fishing_bobber"))
            tick_projectile(e, n);
        break;
    case ENT_MISC:
        if (IS(n, "lightning_bolt")) entity_vt(e)->tick(e);   /* effect-only bolt: state countdown + thunder sounds */
        else if (IS(n, "eye_of_ender_signal")) tick_projectile(e, n);
        else if (IS(n, "evocation_fangs")) entity_set_int(e, "fangs.client_tick", 1);   /* client lifeTicks + crit burst */
        break;
    default: break;
    }
}

void entity_net_tick_remote(World *w) {
    if (!w) return;
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->player || e->isDead) continue;   /* the local player is ticked by player.c */
        e->lastTickPosX = e->posX; e->lastTickPosY = e->posY; e->lastTickPosZ = e->posZ;
        e->ticksExisted++;
        if (e->lv) tick_living(e);
        else if (e->type && !(e->type->flags & ETF_UNKNOWN)) tick_object(e);
        /* a mod entity of its own kind runs its onUpdate on the client too, as vanilla's client does; so does the
         * client half of an entity a Forge mod's class simulates, after the engine moved and animated it */
        if (e->type && (e->type->flags & ETF_SIM) && g_mods_entity_client_tick_hook && !e->isDead) g_mods_entity_client_tick_hook(e);
        else if (e->type && (e->type->flags & ETF_JAVA) && g_mods_entity_tick_hook && !e->isDead) g_mods_entity_tick_hook(e);
        if (e->posY < -64.0 && !e->lv) e->isDead = 1;
        entity_chunk_refile(w, e);   /* [player agent] updateEntityWithOptionalForce's chunk step */
    }
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        if (e->player) entity_chunk_refile(w, e);   /* the local player's, after its own update */
    }
    world_remove_dead_entities(w);
}

/* ------------------------------------------------------------------ potion effects / attributes / vehicles */
/* NetHandlerPlayClient.handleEntityEffect: only living entities; Potion.getPotionById(signed byte) */
int entity_net_add_effect(Entity *e, int potion, int amplifier, int duration, int flags) {
    if (!e || (!e->lv && e->kind != ENT_PLAYER) || potion < 0) return 0;   /* 0 may be a mod's (Forge's registry) */
    entity_add_potion(e, potion, duration, amplifier, (flags & 1) != 0, (flags & 2) != 0);
    return 1;
}

/* handleRemoveEntityEffect: EntityLivingBase.removeActivePotionEffect */
int entity_net_remove_effect(Entity *e, int potion) {
    if (!e || (!e->lv && e->kind != ENT_PLAYER)) return 0;
    potion_remove_active(e, potion);
    return 1;
}

/* handleEntityProperties, one snapshot: setBaseValue + removeAllModifiers. Returns the attribute index for the
 * modifiers that follow, -1 when the entity is not living or the attribute is unknown to this client (vanilla
 * registers an ad-hoc RangedAttribute for those; nothing here would read it). */
int entity_net_attribute_begin(Entity *e, const char *name, double base) {
    if (!e || (!e->lv && e->kind != ENT_PLAYER)) return -1;
    int a = attribute_by_name(name);
    if (a < 0) return -1;
    living_set_base(e, a, base);
    e->lv->attr[a].mod_count = 0;
    return a;
}

void entity_net_attribute_modifier(Entity *e, int attr, int64_t most, int64_t least, double amount, int op) {
    if (!e || !e->lv || attr < 0 || attr >= ATTR_COUNT) return;
    living_add_modifier(e, attr, most, least, "Unknown synced attribute modifier", amount, op, 0);
}

/* handleMoveVehicle: Entity.getLowestRidingEntity, and canPassengerSteer (the controlling passenger is the first
 * one, and only boats and rideable animals have one: minecarts return null from getControllingPassenger). */
Entity *entity_net_steered_vehicle(Entity *player) {
    if (!player) return NULL;
    Entity *v = player;
    while (v->riding) v = v->riding;
    return v != player && entity_net_can_passenger_steer(v) ? v : NULL;
}

static float status_pitch(Entity *e) { return jr_float_diff(&e->rand) * 0.2f + 1.0f; }

/* EntityLivingBase.handleStatusUpdate (with EntityPlayer's sounds) for the statuses every living entity shares: 2 / 33
 * / 36 / 37 hurt, 3 death, 29 / 30 shield block / break, 46 teleport (EntityLivingBase: 128 portal particles along
 * the move). On a client world Entity.playSound plays nothing (WorldClient.playSound ignores a null player; the server
 * sends those sounds), except for the local EntityPlayerSP, which overrides playSound; so only the local player makes
 * the hurt, thorns, death and shield sounds here. Returns 1 when op is one of these. */
int entity_net_living_status(Entity *e, int op) {
    if (!e || (!e->lv && e->kind != ENT_PLAYER)) return 0;
    int local = e->player != NULL;
    World *w = e->world;
    switch (op) {
    case 2: case 33: case 36: case 37:
        e->limbSwingAmount = 1.5f;
        e->hurtResistantTime = 20;                                   /* maxHurtResistantTime */
        e->hurtTime = e->maxHurtTime = 10;
        e->attackedAtYaw = 0.0f;
        if (local) {
            if (op == 33) entity_play_sound(e, "enchant.thorns.hit", 1.0f, status_pitch(e));
            /* EntityPlayer.getHurtSound: ON_FIRE (37), DROWN (36), otherwise the plain hurt sound */
            entity_play_sound(e, op == 37 ? "entity.player.hurt_on_fire" : op == 36 ? "entity.player.hurt_drown" : "entity.player.hurt",
                              1.0f, status_pitch(e));
        }
        return 1;
    case 3:
        if (local) entity_play_sound(e, "entity.player.death", 1.0f, status_pitch(e));
        e->health = 0.0f;
        if (local) {
            /* EntityPlayer.onDeath (cause GENERIC): the body hops and slides away from attackedAtYaw */
            e->motionY = 0.10000000149011612;
            e->motionX = (double)(-mh_cos((e->attackedAtYaw + e->rotationYaw) * 0.017453292f) * 0.1f);
            e->motionZ = (double)(-mh_sin((e->attackedAtYaw + e->rotationYaw) * 0.017453292f) * 0.1f);
        }
        return 1;
    case 29:
        if (local && w) entity_play_sound(e, "item.shield.block", 1.0f, 0.8f + jr_next_float(&w->rand) * 0.4f);
        return 1;
    case 30:
        if (local && w) entity_play_sound(e, "item.shield.break", 0.8f, 0.8f + jr_next_float(&w->rand) * 0.4f);
        return 1;
    case 46:
        for (int j = 0; j < 128 && w; j++) {
            double d = (double)j / 127.0;
            float f = (jr_next_float(&e->rand) - 0.5f) * 0.2f, f1 = (jr_next_float(&e->rand) - 0.5f) * 0.2f,
                  f2 = (jr_next_float(&e->rand) - 0.5f) * 0.2f;
            double x = e->prevPosX + (e->posX - e->prevPosX) * d + (jr_next_double(&e->rand) - 0.5) * (double)e->width * 2.0;
            double y = e->prevPosY + (e->posY - e->prevPosY) * d + jr_next_double(&e->rand) * (double)e->height;
            double z = e->prevPosZ + (e->posZ - e->prevPosZ) * d + (jr_next_double(&e->rand) - 0.5) * (double)e->width * 2.0;
            world_spawn_particle(w, PT_PORTAL, x, y, z, (double)f, (double)f1, (double)f2, 0);
        }
        return 1;
    default:
        return 0;
    }
}

/* EntityLivingBase.lastDamage (EntityPlayerSP.setPlayerSPHealth) */
void entity_net_set_last_damage(Entity *e, float f) {
    if (e && e->lv) e->lv->last_damage = f;
}

/* Entity.setPositionAndRotation */
void entity_net_set_position_and_rotation(Entity *e, double x, double y, double z, float yaw, float pitch) {
    if (!e) return;
    if (x < -3.0E7) x = -3.0E7; else if (x > 3.0E7) x = 3.0E7;
    if (z < -3.0E7) z = -3.0E7; else if (z > 3.0E7) z = 3.0E7;
    if (pitch < -90.0f) pitch = -90.0f; else if (pitch > 90.0f) pitch = 90.0f;
    e->prevPosX = x; e->prevPosY = y; e->prevPosZ = z;
    e->prevRotationYaw = yaw;
    e->prevRotationPitch = pitch;
    e->interp_steps = 0;
    entity_set_position(e, x, y, z);
    e->rotationYaw = fmodf(yaw, 360.0f);       /* setRotation */
    e->rotationPitch = fmodf(pitch, 360.0f);
}
