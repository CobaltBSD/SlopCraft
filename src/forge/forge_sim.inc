/* forge_sim.inc - (included at the end of forge_bridge.c) the engine half of the entities a Forge mod's own classes simulate (slopcraft.forge.Sim).
 *
 * THE SPLIT. An entity of a class a Forge mod registered runs as it does under Forge: its Java object's onUpdate is
 * its tick - its AI tasks, its path finder and move helper, vanilla's travel() of the classes it extends - and the
 * engine entity under it is its body in the world. The engine keeps what it keeps for every entity: the world and
 * the collision against it (the Java's move() is entity_move), the chunk it is saved in, the tracker that sends it
 * to the clients, its health and the damage it takes, fire, air, potions and equipment. So there is still one world
 * and one simulation of it, and each entity is simulated once: by the engine (vanilla's own types, the Lua mods'
 * mobs, the few Forge classes that stay the engine's views: see Sim.java) or by its Java.
 *
 * THE TYPE. A sim's EntityType keeps the vanilla base it was registered with (its renderer, its client-side
 * interpolation and animation, its flags), but the virtual methods the engine calls on it from outside its tick are
 * trampolines into the Java object (Sim.virt): the tick itself, attackEntityFrom, onDeath, onDeathUpdate,
 * knockBack, fall, the sounds, processInitialInteract, the passengers' placement, canDespawn and the spawning checks.
 * The Java object's default for each (a mod's override calling super) is the engine's own again, reached through
 * the natives below with "direct" set, so an override sits exactly where it sits in Forge.
 *
 * THE NATIVES (slopcraft.forge.SimNative): what the Java pushes after every call (position, motion, rotations,
 * size, flags, body and head yaw, limb swing...), the engine's base tick, the engine's damage and death, the
 * entities a living thing remembers (revenge target, attacking player, attack target), a status or a vanilla packet
 * to the players tracking an entity, the parts of a multi-part entity, boss bars and spawn points. */
#include "../advancements.h"
#include "../scoreboard.h"
#include "../server_internal.h"
#include "../commands.h"

static jclass g_sim;                                        /* slopcraft.forge.Sim, a global ref */
static jmethodID m_tick, m_virt, m_virt_s;

/* ------------------------------------------------------------------ per entity */

typedef struct SimState {
    int handle;                 /* the Java class's handle (ModEntityDef.java) */
    int parent, part_index;     /* a part of a multi-part entity: its parent's id (0: not a part) and its index */
    int collidable, pushable;   /* canBeCollidedWith / canBePushed at the Java's last tick (-1: not yet asked) */
    int pending_spawn;          /* onInitialSpawn is still to run, before the first tick */
} SimState;

static SimState *sim_state(Entity *e) {
    SimState *s = (SimState *)e->forge;
    if (!s) {
        const ModEntityDef *d = e->type ? mods_entity_def_by_id(e->type->legacy_id) : NULL;
        s = xcalloc(1, sizeof *s);
        s->handle = d ? d->java : 0;
        s->collidable = s->pushable = -1;
        e->forge = s;
    }
    return s;
}

static int is_sim(const Entity *e) { return e && e->type && ((e->type->flags & ETF_SIM) || e->own_vt); }

/* the vt each sim type had before its trampolines went in: the engine's own behaviour of its base, which is what an
 * unanswered call (a Java exception, a class that does not know the op) falls back to */
#define SIM_TYPES 512
static EntityVT g_orig[SIM_TYPES];
static const EntityVT *orig(const Entity *e) {
    int i = e->type ? e->type->legacy_id - MOD_ENTITY_ID_FIRST : -1;
    if (e->own_vt && e->type && e->type->vt) return e->type->vt;     /* a vanilla kind's own behaviour */
    return i >= 0 && i < SIM_TYPES ? &g_orig[i] : entity_vt(e);
}

/* ------------------------------------------------------------------ the calls into the Java object */

/* A call for the client's copy of an entity takes the bus lock alone, as the Forge layer's other entries do
 * (mods.h, THREADING): its Java cannot run Lua, and an event it fires that a Lua handler listens to takes the tick
 * lock on its way (mods_fire). With mods_lock the client's thread waited out the rest of the server's tick for
 * every one of them - each Twilight Forest mob drawn asks isChild. On the server's thread the two are the same. */
static void sim_lock(const Entity *e, const char *site) {
    if (e->world->is_remote) mods_lock_forge_at(site);
    else mods_lock_at(site);
}

/* Sim.virt's ops (Sim.V_*) */
enum { SV_CAN_DESPAWN = 1, SV_CAN_COLLIDE, SV_CAN_PUSH, SV_EYE_HEIGHT, SV_POTION_OK, SV_ATTRIBUTE, SV_BREATHE, SV_IS_CHILD,
       SV_VOLUME, SV_PITCH, SV_XP, SV_SPAWN_HERE, SV_NOT_COLLIDING, SV_MAX_IN_CHUNK, SV_INITIAL_SPAWN, SV_INVULNERABLE,
       SV_KNOCKBACK, SV_FALL, SV_DEATH, SV_DEATH_UPDATE, SV_INTERACT, SV_COLLIDE_PLAYER, SV_MOUNTED_Y, SV_Y_OFFSET,
       SV_UPDATE_PASSENGER, SV_FIT_PASSENGER, SV_LIGHTNING, SV_KILLED, SV_HIT_BY, SV_STEP, SV_TALK, SV_CAN_ATTACK,
       SV_PART_ATTACK, SV_STATUS, SV_SOLID, SV_LEASH, SV_ATTACK, SV_TRACK };
enum { SVS_HURT = 1, SVS_DEATH, SVS_AMBIENT, SVS_LOOT };

static double sim_call(const Entity *ce, int op, int i0, int i1, int i2, double d0, double d1, double d2, const char *s) {
    Entity *e = (Entity *)ce;
    JNIEnv *env = fj_get_env();
    SimState *st;
    jstring js = NULL;
    jdouble r;
    if (!env || !g_sim || !e || !e->world || !e->type) return NAN;
    st = sim_state(e);
    if (st->handle <= 0) return NAN;
    if (s && !(js = fj_str(env, s))) return NAN;
    sim_lock(e, __func__);
    r = (*env)->CallStaticDoubleMethod(env, g_sim, m_virt, (jint)op, (jint)st->handle, (jint)e->id, (jint)e->world->dimension,
                                       e->world->is_remote ? JNI_TRUE : JNI_FALSE, (jint)i0, (jint)i1, (jint)i2, d0, d1, d2, js);
    mods_unlock();
    if (js) (*env)->DeleteLocalRef(env, js);
    if (fj_check(env, "Sim.virt")) return NAN;
    return r;
}

/* a string answer (a sound event's name): copied into buf; NULL when the Java had none to give */
static const char *sim_call_s(Entity *e, int op, int i0, int i1, int i2, const char *s, char *buf, size_t n) {
    JNIEnv *env = fj_get_env();
    SimState *st;
    jstring js = NULL, r;
    if (!env || !g_sim || !e || !e->world || !e->type) return NULL;
    st = sim_state(e);
    if (st->handle <= 0) return NULL;
    if (s && !(js = fj_str(env, s))) return NULL;
    sim_lock(e, __func__);
    r = (jstring)(*env)->CallStaticObjectMethod(env, g_sim, m_virt_s, (jint)op, (jint)st->handle, (jint)e->id,
                                                (jint)e->world->dimension, e->world->is_remote ? JNI_TRUE : JNI_FALSE,
                                                (jint)i0, (jint)i1, (jint)i2, js);
    mods_unlock();
    if (js) (*env)->DeleteLocalRef(env, js);
    if (fj_check(env, "Sim.virtS") || !r) return NULL;
    fj_cstr(env, r, buf, n);
    (*env)->DeleteLocalRef(env, r);
    return buf;
}

/* ---- the trampolines */

static void t_tick(Entity *e) {
    JNIEnv *env = fj_get_env();
    SimState *st = sim_state(e);
    int pending = st->pending_spawn;
    if (!env || !g_sim || st->handle <= 0 || !e->world) return;
    st->pending_spawn = 0;
    sim_lock(e, __func__);
    (*env)->CallStaticVoidMethod(env, g_sim, m_tick, (jint)st->handle, (jint)e->id, (jint)e->world->dimension,
                                 e->world->is_remote ? JNI_TRUE : JNI_FALSE, pending ? JNI_TRUE : JNI_FALSE);
    fj_check(env, "Sim.tick");
    mods_unlock();
}

/* the client's copy: the engine interpolates it as it does its base type, then the Java runs its client half */
static void forge_sim_client_tick(Entity *e) { if (is_sim(e)) t_tick(e); }

static void source_args(const DamageSource *s, int *imm, int *src, int *flags) {
    *imm = s && s->immediate ? s->immediate->id : -1;
    *src = s && s->source ? s->source->id : -1;
    *flags = s ? (int)s->flags : 0;
}

static int t_attack_from(Entity *e, const DamageSource *s, float amount) {
    int a, b, f;
    double r;
    source_args(s, &a, &b, &f);
    r = sim_call(e, SV_ATTACK, a, b, f, amount, 0, 0, s && s->name ? s->name : "generic");
    if (isnan(r)) return orig(e)->attack_from ? orig(e)->attack_from(e, s, amount) : 0;
    return r != 0;
}

static int t_invulnerable(Entity *e, const DamageSource *s) {
    int a, b, f;
    double r;
    source_args(s, &a, &b, &f);
    r = sim_call(e, SV_INVULNERABLE, a, b, f, 0, 0, 0, s && s->name ? s->name : "generic");
    if (isnan(r)) return orig(e)->is_invulnerable_to ? orig(e)->is_invulnerable_to(e, s) : 0;
    return r != 0;
}

static void t_on_death(Entity *e, const DamageSource *s) {
    int a, b, f;
    source_args(s, &a, &b, &f);
    if (isnan(sim_call(e, SV_DEATH, a, b, f, 0, 0, 0, s && s->name ? s->name : "generic")) && orig(e)->on_death)
        orig(e)->on_death(e, s);
}

static void t_on_death_update(Entity *e) {
    if (isnan(sim_call(e, SV_DEATH_UPDATE, 0, 0, 0, 0, 0, 0, NULL)) && orig(e)->on_death_update) orig(e)->on_death_update(e);
}

static void t_knock_back(Entity *e, Entity *src, float strength, double dx, double dz) {
    if (isnan(sim_call(e, SV_KNOCKBACK, src ? src->id : -1, 0, 0, strength, dx, dz, NULL)) && orig(e)->knock_back)
        orig(e)->knock_back(e, src, strength, dx, dz);
}

static void t_fall(Entity *e, float dist, float mult) {
    if (isnan(sim_call(e, SV_FALL, 0, 0, 0, dist, mult, 0, NULL)) && orig(e)->fall) orig(e)->fall(e, dist, mult);
}

static int t_process_interact(Entity *e, Entity *player, int hand) {
    double r = sim_call(e, SV_INTERACT, player ? player->id : -1, hand, 0, 0, 0, 0, NULL);
    if (isnan(r)) return orig(e)->process_interact ? orig(e)->process_interact(e, player, hand) : 0;
    return r != 0;
}

static void t_collide_with_player(Entity *e, Entity *player) {
    if (isnan(sim_call(e, SV_COLLIDE_PLAYER, player ? player->id : -1, 0, 0, 0, 0, 0, NULL)) && orig(e)->collide_with_player)
        orig(e)->collide_with_player(e, player);
}

/* asked often (every ray trace, every push): the answer the Java gave at its last tick */
static int t_can_collide(const Entity *e) {
    SimState *st = sim_state((Entity *)e);
    if (st->collidable < 0) {
        double r = sim_call(e, SV_CAN_COLLIDE, 0, 0, 0, 0, 0, 0, NULL);
        st->collidable = isnan(r) ? (orig(e)->can_be_collided_with ? orig(e)->can_be_collided_with(e) : !e->isDead) : r != 0;
    }
    return st->collidable && !e->isDead;
}

static int t_can_push(const Entity *e) {
    SimState *st = sim_state((Entity *)e);
    if (st->pushable < 0) {
        double r = sim_call(e, SV_CAN_PUSH, 0, 0, 0, 0, 0, 0, NULL);
        st->pushable = isnan(r) ? (orig(e)->can_be_pushed ? orig(e)->can_be_pushed(e) : 0) : r != 0;
    }
    return st->pushable && !e->isDead;
}

static float t_eye_height(const Entity *e) { return e->eyeHeight > 0.0f ? e->eyeHeight : e->height * 0.85f; }

static double t_mounted_y(Entity *e) {
    double r = sim_call(e, SV_MOUNTED_Y, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->mounted_y_offset ? orig(e)->mounted_y_offset(e) : (double)e->height * 0.75) : r;
}

static double t_y_offset(Entity *e) {
    double r = sim_call(e, SV_Y_OFFSET, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->y_offset ? orig(e)->y_offset(e) : 0.0) : r;
}

void entity_update_passenger_default(Entity *vehicle, Entity *passenger);   /* entity.c */

static void t_update_passenger(Entity *e, Entity *passenger) {
    if (isnan(sim_call(e, SV_UPDATE_PASSENGER, passenger ? passenger->id : -1, 0, 0, 0, 0, 0, NULL))) {
        if (orig(e)->update_passenger) orig(e)->update_passenger(e, passenger);
        else entity_update_passenger_default(e, passenger);
    }
}

static int t_can_fit_passenger(Entity *e, Entity *passenger) {
    double r = sim_call(e, SV_FIT_PASSENGER, passenger ? passenger->id : -1, 0, 0, 0, 0, 0, NULL);
    if (isnan(r)) return orig(e)->can_fit_passenger ? orig(e)->can_fit_passenger(e, passenger) : e->passenger_count < 1;
    return r != 0;
}

static void t_struck(Entity *e, Entity *bolt) {
    if (isnan(sim_call(e, SV_LIGHTNING, bolt ? bolt->id : -1, 0, 0, 0, 0, 0, NULL)) && orig(e)->on_struck_by_lightning)
        orig(e)->on_struck_by_lightning(e, bolt);
}

static void t_killed(Entity *e, Entity *victim) {
    if (isnan(sim_call(e, SV_KILLED, victim ? victim->id : -1, 0, 0, 0, 0, 0, NULL)) && orig(e)->on_kill_entity)
        orig(e)->on_kill_entity(e, victim);
}

static int t_hit_by(Entity *e, Entity *attacker) {
    double r = sim_call(e, SV_HIT_BY, attacker ? attacker->id : -1, 0, 0, 0, 0, 0, NULL);
    if (isnan(r)) return orig(e)->hit_by_entity ? orig(e)->hit_by_entity(e, attacker) : 0;
    return r != 0;
}

static const char *t_hurt_sound(Entity *e, const DamageSource *s) {
    static char buf[128];
    int a, b, f;
    source_args(s, &a, &b, &f);
    const char *r = sim_call_s(e, SVS_HURT, a, b, f, s && s->name ? s->name : "generic", buf, sizeof buf);
    if (!r) return orig(e)->hurt_sound ? orig(e)->hurt_sound(e, s) : NULL;
    return r[0] ? r : NULL;
}

static const char *t_death_sound(Entity *e) {
    static char buf[128];
    const char *r = sim_call_s(e, SVS_DEATH, 0, 0, 0, NULL, buf, sizeof buf);
    if (!r) return orig(e)->death_sound ? orig(e)->death_sound(e) : NULL;
    return r[0] ? r : NULL;
}

static float t_volume(Entity *e) {
    double r = sim_call(e, SV_VOLUME, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->sound_volume ? orig(e)->sound_volume(e) : 1.0f) : (float)r;
}

static float t_pitch(Entity *e) {
    double r = sim_call(e, SV_PITCH, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->sound_pitch ? orig(e)->sound_pitch(e) : 1.0f) : (float)r;
}

static int t_can_despawn(Entity *e) {
    double r = sim_call(e, SV_CAN_DESPAWN, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->can_despawn ? orig(e)->can_despawn(e) : 1) : r != 0;
}

static int t_can_spawn_here(Entity *e) {
    double r = sim_call(e, SV_SPAWN_HERE, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->can_spawn_here ? orig(e)->can_spawn_here(e) : 1) : r != 0;
}

static int t_not_colliding(Entity *e) {
    double r = sim_call(e, SV_NOT_COLLIDING, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->is_not_colliding ? orig(e)->is_not_colliding(e) : 1) : r != 0;
}

static int t_max_in_chunk(Entity *e) {
    double r = sim_call(e, SV_MAX_IN_CHUNK, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->max_spawned_in_chunk ? orig(e)->max_spawned_in_chunk(e) : 4) : (int)r;
}

/* onInitialSpawn: before the new mob's first tick (it is not in the world yet: the tick runs it) */
static void t_initial_spawn(Entity *e, float clamped) {
    (void)clamped;
    sim_state(e)->pending_spawn = 1;
}

static int t_creature_attribute(const Entity *e) {
    double r = sim_call(e, SV_ATTRIBUTE, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->creature_attribute ? orig(e)->creature_attribute(e) : CREATURE_UNDEFINED) : (int)r;
}

static int t_breathe(Entity *e) {
    double r = sim_call(e, SV_BREATHE, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->can_breathe_underwater ? orig(e)->can_breathe_underwater(e) : 0) : r != 0;
}

static int t_is_child(const Entity *e) {
    double r = sim_call(e, SV_IS_CHILD, 0, 0, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->is_child ? orig(e)->is_child(e) : 0) : r != 0;
}

static int t_potion_ok(Entity *e, int potion) {
    double r = sim_call(e, SV_POTION_OK, potion, 1, 0, 0, 0, 0, NULL);
    return isnan(r) ? (orig(e)->is_potion_applicable ? orig(e)->is_potion_applicable(e, potion) : 1) : r != 0;
}

static void t_step_sound(Entity *e, int x, int y, int z, BState s) {
    if (isnan(sim_call(e, SV_STEP, x, y, z, (double)((BS_ID(s) & 4095) | ((BS_INDEX(s) & 15) << 12)), 0, 0, NULL))
        && orig(e)->step_sound)
        orig(e)->step_sound(e, x, y, z, s);
}

static int t_solid_box(Entity *e, AABB *out) {
    double r = sim_call(e, SV_SOLID, 0, 0, 0, 0, 0, 0, NULL);
    if (isnan(r)) return orig(e)->solid_box ? orig(e)->solid_box(e, out) : 0;
    if (r == 0) return 0;
    *out = e->bb;
    return 1;
}

static void sim_trampolines(EntityVT *vt, int living);

/* mods.h g_forge_sim_type_hook: a type whose class a Forge mod simulates gets its trampolines (mods.c calls it as
 * the type is registered) */
static void sim_type(const EntityType *ct, const ModEntityDef *d) {
    EntityVT *vt = (EntityVT *)ct->vt;
    int i = ct->legacy_id - MOD_ENTITY_ID_FIRST;
    (void)d;
    if (!vt || i < 0 || i >= SIM_TYPES) return;
    g_orig[i] = *vt;
    sim_trampolines(vt, (ct->flags & ETF_LIVING) != 0);
}

/* A mod's subclass of one of vanilla's kinds that it never registered (Twilight Forest's ur-ghast fireball): Forge's
 * tracker sends it to the clients as that vanilla kind, so the engine entity is one, but on the server the mod's
 * object is its simulation, as Forge's World.updateEntity runs the object's onUpdate. The entity gets a vt of its
 * own: the kind's, with the trampolines in (one per vanilla kind, made when first needed). */
static EntityVT g_own_vts[MOD_ENTITY_ID_FIRST];
static unsigned char g_own_vt_made[MOD_ENTITY_ID_FIRST];

static void JNICALL n_own_sim(JNIEnv *env, jclass c, jint dim, jint id, jint handle) {
    Entity *e = entity_of(dim, 0, id);
    int k;
    (void)env; (void)c;
    if (!e || !e->type || !e->type->vt || handle <= 0) return;
    k = e->type->legacy_id;
    if (k < 0 || k >= MOD_ENTITY_ID_FIRST) return;
    if (!g_own_vt_made[k]) {
        g_own_vts[k] = *e->type->vt;
        sim_trampolines(&g_own_vts[k], (e->type->flags & ETF_LIVING) != 0);
        g_own_vt_made[k] = 1;
    }
    sim_state(e)->handle = handle;
    e->own_vt = &g_own_vts[k];
}

static void sim_trampolines(EntityVT *vt, int living) {
    vt->tick = t_tick;
    vt->attack_from = t_attack_from;
    vt->is_invulnerable_to = t_invulnerable;
    vt->fall = t_fall;
    vt->process_interact = t_process_interact;
    vt->collide_with_player = t_collide_with_player;
    vt->can_be_collided_with = t_can_collide;
    vt->can_be_pushed = t_can_push;
    vt->eye_height = t_eye_height;
    vt->mounted_y_offset = t_mounted_y;
    vt->y_offset = t_y_offset;
    vt->update_passenger = t_update_passenger;
    vt->can_fit_passenger = t_can_fit_passenger;
    vt->on_struck_by_lightning = t_struck;
    vt->on_kill_entity = t_killed;
    vt->hit_by_entity = t_hit_by;
    vt->step_sound = t_step_sound;
    if (!living) return;
    vt->on_death = t_on_death;
    vt->on_death_update = t_on_death_update;
    vt->knock_back = t_knock_back;
    vt->hurt_sound = t_hurt_sound;
    vt->death_sound = t_death_sound;
    vt->sound_volume = t_volume;
    vt->sound_pitch = t_pitch;
    vt->can_despawn = t_can_despawn;
    vt->can_spawn_here = t_can_spawn_here;
    vt->is_not_colliding = t_not_colliding;
    vt->max_spawned_in_chunk = t_max_in_chunk;
    vt->on_initial_spawn = t_initial_spawn;
    vt->creature_attribute = t_creature_attribute;
    vt->can_breathe_underwater = t_breathe;
    vt->is_child = t_is_child;
    vt->is_potion_applicable = t_potion_ok;
    (void)t_solid_box;
}

/* ------------------------------------------------------------------ natives */

static void JNICALL n_entity_sim(JNIEnv *env, jclass c, jstring mod, jstring name, jint flags) {
    char m[64], n[64];
    (void)c;
    mods_entity_set_sim(fj_cstr(env, mod, m, sizeof m), fj_cstr(env, name, n, sizeof n), flags);
}

/* Sim.push's layout: see there */
static void JNICALL n_push(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jdoubleArray arr, jstring name) {
    Entity *e = entity_of(dim, remote, id);
    jdouble v[42];
    jsize n;
    (void)c;
    if (!e || !arr) return;
    n = (*env)->GetArrayLength(env, arr);
    if (n > 42) n = 42;
    memset(v, 0, sizeof v);
    (*env)->GetDoubleArrayRegion(env, arr, 0, n, v);
    if (n < 42) return;
    {
        SimState *st = sim_state(e);
        if (v[38] > 0.0) e->eyeHeight = (float)v[38];
        st->collidable = v[39] != 0;
        st->pushable = v[40] != 0;
    }
    if (remote) return;   /* a client's copy moves as the server says: only what the client asks of it came */
    if (v[0] != e->posX || v[1] != e->posY || v[2] != e->posZ) entity_set_position(e, v[0], v[1], v[2]);
    e->motionX = v[3]; e->motionY = v[4]; e->motionZ = v[5];
    e->rotationYaw = (float)v[6]; e->rotationPitch = (float)v[7];
    e->onGround = v[10] != 0; e->fallDistance = (float)v[11];
    if ((float)v[12] > 0.0f && (float)v[13] > 0.0f && ((float)v[12] != e->width || (float)v[13] != e->height))
        entity_set_size(e, (float)v[12], (float)v[13]);
    e->stepHeight = (float)v[14]; e->noClip = v[15] != 0;
    int flags = (int)v[16];
    e->sneaking = (flags >> 1) & 1; e->sprinting = (flags >> 3) & 1; e->invisible = (flags >> 5) & 1;
    e->glowing = (flags >> 6) & 1;
    e->isImmuneToFire = v[17] != 0;
    e->portal_cooldown = (int)v[26]; e->isAirBorne = v[27] != 0;
    e->collidedHorizontally = v[28] != 0; e->collidedVertically = v[29] != 0;
    e->collided = e->collidedHorizontally || e->collidedVertically;
    e->silent = v[30] != 0; e->no_gravity = v[31] != 0; e->custom_name_visible = v[32] != 0; e->invulnerable = v[33] != 0;
    e->entityCollisionReduction = v[34];
    if (e->lv) {
        e->rotationYawHead = (float)v[8]; e->renderYawOffset = (float)v[9];
        e->limbSwing = (float)v[18]; e->limbSwingAmount = (float)v[19]; e->prevLimbSwingAmount = (float)v[20];
        e->swingProgress = (float)v[21]; e->prevSwingProgress = (float)v[22];
        e->moveForward = (float)v[23]; e->moveStrafing = (float)v[24]; e->deathTime = (int)v[25];
        e->isJumping = v[36] != 0;
        e->lv->fall_flying = (flags >> 7) & 1;
    }
    if (e->lv) e->lv->no_ai = v[41] != 0;
    if (name) {
        /* every push of every sim carries its name, nearly always none: that answer needs no conversion (a
         * GetStringUTFChars is a malloc and a copy, and was half of what a push cost) */
        char nm[256];
        jsize len = (*env)->GetStringLength(env, name), ulen = len ? (*env)->GetStringUTFLength(env, name) : 0;
        if (!len) nm[0] = 0;
        else if (ulen < (jsize)sizeof nm) { (*env)->GetStringUTFRegion(env, name, 0, len, nm); nm[ulen] = 0; }
        else fj_cstr(env, name, nm, sizeof nm);
        if (nm[0] && (!e->custom_name || strcmp(e->custom_name, nm))) { free(e->custom_name); e->custom_name = xstrdup(nm); }
        else if (!nm[0] && e->custom_name) { free(e->custom_name); e->custom_name = NULL; }
    }
}

static void JNICALL n_base_update(JNIEnv *env, jclass c, jint dim, jint id, jboolean living) {
    Entity *e = entity_of(dim, 0, id);
    (void)env; (void)c;
    if (!e) return;
    if (living && e->lv) living_base_update(e);
    else entity_base_update(e);
}

/* DamageSource.damageType -> the engine's DMG_* id, and the name kept for good (the engine's DamageSource holds the
 * pointer: a mod's own damage type, "twilightforest.lichBolt", has to outlive the call) */
static const char *intern(const char *s) {
    static char **names;
    static int count, cap;
    for (int i = 0; i < count; i++) if (!strcmp(names[i], s)) return names[i];
    if (count == cap) { cap = cap ? cap * 2 : 64; names = xrealloc(names, sizeof(char *) * (size_t)cap); }
    names[count] = xstrdup(s);
    return names[count++];
}

static int sim_damage_id(const char *t) {
    static const struct { const char *name; int id; } T[] = {
        {"generic", DMG_GENERIC}, {"inFire", DMG_IN_FIRE}, {"onFire", DMG_ON_FIRE}, {"lava", DMG_LAVA},
        {"fall", DMG_FALL}, {"outOfWorld", DMG_OUT_OF_WORLD}, {"starve", DMG_STARVE}, {"hotFloor", DMG_HOT_FLOOR},
        {"inWall", DMG_IN_WALL}, {"cramming", DMG_CRAMMING}, {"drown", DMG_DROWN}, {"cactus", DMG_CACTUS},
        {"flyIntoWall", DMG_FLY_INTO_WALL}, {"explosion", DMG_EXPLOSION}, {"magic", DMG_MAGIC},
        {"wither", DMG_WITHER}, {"anvil", DMG_ANVIL}, {"fallingBlock", DMG_FALLING_BLOCK},
        {"lightningBolt", DMG_LIGHTNING}, {"mob", DMG_MOB}, {"player", DMG_PLAYER}, {"arrow", DMG_ARROW},
        {"thrown", DMG_THROWN}, {"fireball", DMG_FIREBALL}, {"indirectMagic", DMG_INDIRECT_MAGIC},
        {"thorns", DMG_THORNS}, {"dragonBreath", DMG_DRAGON_BREATH}, {"fireworks", DMG_FIREWORKS},
        {"explosion.player", DMG_EXPLOSION_PLAYER},
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (!strcmp(T[i].name, t)) return T[i].id;
    return DMG_GENERIC;
}

static DamageSource make_source(World *w, const char *type, int imm, int src, int flags) {
    DamageSource s;
    memset(&s, 0, sizeof s);
    s.type = sim_damage_id(type);
    s.name = intern(type);
    s.immediate = imm >= 0 && w ? world_entity_by_id(w, imm) : NULL;
    s.source = src >= 0 && w ? world_entity_by_id(w, src) : NULL;
    if (!s.source) s.source = s.immediate;
    s.flags = (unsigned)flags;
    s.hunger = (flags & DS_UNBLOCKABLE) ? 0.0f : 0.1f;
    return s;
}

static jboolean JNICALL n_damage(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring type, jint imm, jint src,
                                 jint flags, jfloat amount, jboolean direct) {
    Entity *e = entity_of(dim, remote, id);
    char t[128];
    DamageSource s;
    (void)c;
    if (!e) return JNI_FALSE;
    s = make_source(e->world, fj_cstr(env, type, t, sizeof t), imm, src, flags);
    if (direct) {
        /* a sim's super.attackEntityFrom: the engine's own damage of a living thing (or none, for another entity) */
        if (e->lv) return living_attack_from(e, &s, amount) ? JNI_TRUE : JNI_FALSE;
        return JNI_FALSE;
    }
    return entity_attack_from(e, &s, amount) ? JNI_TRUE : JNI_FALSE;
}

/* EntityLivingBase.onDeath's engine half for a sim: LivingDeathEvent (Lua and Forge handlers), the killer's
 * onKillEntity, the advancements and statistics, the scoreboard; the Java drops the loot itself */
static jboolean JNICALL n_death(JNIEnv *env, jclass c, jint dim, jint id, jstring type, jint imm, jint src, jint flags) {
    Entity *e = entity_of(dim, 0, id);
    char t[128];
    DamageSource s;
    (void)c;
    if (!e || !e->lv) return JNI_TRUE;
    if (e->lv->dead) return JNI_FALSE;
    s = make_source(e->world, fj_cstr(env, type, t, sizeof t), imm, src, flags);
    if (!mods_event_entity_death_by(e, s.name, s.source, s.immediate)) return JNI_FALSE;
    if (s.source && s.source->type) {
        const EntityVT *svt = entity_vt(s.source);
        if (svt->on_kill_entity) svt->on_kill_entity(s.source, e);
    }
    e->lv->dead = 1;
    adv_on_death(e, &s);
    sb_on_death(e, combat_death_attacker(e));
    return JNI_TRUE;
}

static jint JNICALL n_related(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint which) {
    Entity *e = entity_of(dim, remote, id), *o;
    (void)env; (void)c;
    if (!e || !e->lv) return -1;
    o = which == 0 ? e->lv->revenge_target : which == 1 ? e->lv->attacking_player : e->lv->attack_target;
    return o && !o->isDead ? o->id : -1;
}

static void JNICALL n_set_related(JNIEnv *env, jclass c, jint dim, jint id, jint which, jint other) {
    Entity *e = entity_of(dim, 0, id), *o;
    (void)env; (void)c;
    if (!e || !e->lv) return;
    o = other >= 0 ? world_entity_by_id(e->world, other) : NULL;
    if (which == 0) living_set_revenge_target(e, o);
    else if (which == 2) living_set_attack_target(e, o);
    else e->lv->attacking_player = o;
}

/* an entity's state a view reads or sets by name, beside the per-type keys entity_get_int knows */
static int prop(Entity *e, const char *k, int set, double v, double *out) {
    Living *lv = e->lv;
    if (!strcmp(k, "air")) { if (set) e->air = (int)v; *out = e->air; return 1; }
    if (!strcmp(k, "silent")) { if (set) e->silent = v != 0; *out = e->silent; return 1; }
    if (!strcmp(k, "no_gravity")) { if (set) e->no_gravity = v != 0; *out = e->no_gravity; return 1; }
    if (!strcmp(k, "invisible")) { if (set) e->invisible = v != 0; *out = e->invisible; return 1; }
    if (!strcmp(k, "glowing")) { if (set) e->glowing = v != 0; *out = e->glowing; return 1; }
    if (!strcmp(k, "invulnerable")) { if (set) e->invulnerable = v != 0; *out = e->invulnerable; return 1; }
    if (!strcmp(k, "custom_name_visible")) { if (set) e->custom_name_visible = v != 0; *out = e->custom_name_visible; return 1; }
    if (!strcmp(k, "fire")) { if (set) e->fire = (int)v; *out = e->fire; return 1; }
    /* EntityPlayer's: the attack cooldown (ticksSinceLastSwing: getCooledAttackStrength, resetCooldown), the score
     * (getScore / setScore, PLAYER_SCORE), the skin parts shown (isWearing, PLAYER_MODEL_FLAG: a server's player's
     * from its CPacketClientSettings, a client's from the data parameter) */
    if (e->kind == ENT_PLAYER && e->player) {
        Player *p = e->player;
        if (!strcmp(k, "player.swing_ticks")) { if (set) p->ticks_since_last_swing = (int)v; *out = p->ticks_since_last_swing; return 1; }
        if (!strcmp(k, "player.score")) { if (set) p->score = (int)v; *out = p->score; return 1; }
        if (!strcmp(k, "player.skin_parts")) {
            const ServerPlayer *sp = e->world && !e->world->is_remote ? sv_player_of(e) : NULL;
            *out = sp ? sp->settings.skin_parts : e->model_parts_set ? e->model_parts : 0x7F;
            return 1;
        }
    }
    /* EntityItem.setNoDespawn (-6000) / setAgeToCreativeDespawnTime (4800): the item's age, which it despawns by */
    if (!strcmp(k, "item.age") && e->kind == ENT_ITEM) { if (set) e->age = (int)v; *out = e->age; return 1; }
    /* [fgmisc] Forge's EntityItem.lifespan, the age it expires at (6000 + the extra life an ItemExpireEvent gave) */
    if (!strcmp(k, "item.lifespan") && e->kind == ENT_ITEM) {
        if (set) e->item_extra_life = (int)v - 6000;
        *out = 6000 + e->item_extra_life;
        return 1;
    }
    if (!lv) return 0;
    if (!strcmp(k, "health")) { if (set) living_set_health(e, (float)v); *out = e->health; return 1; }
    if (!strcmp(k, "absorption")) { if (set) lv->absorption_amount = (float)(v < 0 ? 0 : v); *out = lv->absorption_amount; return 1; }
    if (!strcmp(k, "revenge_timer")) { if (set) lv->revenge_timer = (int)v; *out = lv->revenge_timer; return 1; }
    if (!strcmp(k, "swing")) { if (set) living_swing_arm(e, (int)v); *out = e->swingProgress; return 1; }
    if (!strcmp(k, "no_ai")) { if (set) lv->no_ai = v != 0; *out = lv->no_ai; return 1; }
    if (!strcmp(k, "persistence")) { if (set) lv->persistence_required = v != 0; *out = lv->persistence_required; return 1; }
    if (!strcmp(k, "recently_hit")) { if (set) e->recentlyHit = (int)v; *out = e->recentlyHit; return 1; }
    if (!strcmp(k, "hurt_time")) { if (set) e->hurtTime = (int)v; *out = e->hurtTime; return 1; }
    if (!strcmp(k, "hurt_resistant_time")) { if (set) e->hurtResistantTime = (int)v; *out = e->hurtResistantTime; return 1; }
    return 0;
}

/* forge_ext.c's Engine.entityInt / entityFloat ask here first */
int forge_sim_prop(Entity *e, const char *key, int set, double value, double *out) { return e ? prop(e, key, set, value, out) : 0; }

static jdouble JNICALL n_prop(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring key, jboolean set, jdouble value) {
    Entity *e = entity_of(dim, remote, id);
    char k[64];
    double out = 0;
    (void)c;
    if (!e) return 0;
    fj_cstr(env, key, k, sizeof k);
    if (prop(e, k, set, value, &out)) return out;
    if (set) return entity_set_int(e, k, (int)value);
    return entity_get_int(e, k, 0);
}

static jstring JNICALL n_string(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring key) {
    Entity *e = entity_of(dim, remote, id);
    char k[64];
    (void)c;
    if (!e) return NULL;
    fj_cstr(env, key, k, sizeof k);
    if (!strcmp(k, "custom_name")) return fj_str(env, e->custom_name ? e->custom_name : "");
    if (!strcmp(k, "item.owner")) return fj_str(env, e->item_owner ? e->item_owner : "");
    if (!strcmp(k, "item.thrower")) return fj_str(env, e->item_thrower ? e->item_thrower : "");
    const char *s = entity_get_string(e, k, NULL);
    return s ? fj_str(env, s) : NULL;
}

static void JNICALL n_set_string(JNIEnv *env, jclass c, jint dim, jint id, jstring key, jstring value) {
    Entity *e = entity_of(dim, 0, id);
    char k[64], v[256];
    (void)c;
    if (!e) return;
    fj_cstr(env, key, k, sizeof k);
    fj_cstr(env, value, v, sizeof v);
    if (!strcmp(k, "custom_name")) {
        free(e->custom_name);
        e->custom_name = v[0] ? xstrdup(v) : NULL;
    }
    /* EntityItem.setOwner / setThrower */
    if (!strcmp(k, "item.owner")) entity_item_set_owner(e, v[0] ? v : NULL);
    if (!strcmp(k, "item.thrower")) entity_item_set_thrower(e, v[0] ? v : NULL);
}

static void JNICALL n_set_uuid(JNIEnv *env, jclass c, jint dim, jint id, jlong most, jlong least) {
    Entity *e = entity_of(dim, 0, id);
    (void)env; (void)c;
    if (!e || e->kind == ENT_PLAYER) return;
    e->uuid_most = most;
    e->uuid_least = least;
}

static void JNICALL n_status(JNIEnv *env, jclass c, jint dim, jint id, jint state) {
    Entity *e = entity_of(dim, 0, id);
    (void)env; (void)c;
    if (e) entity_status_broadcast(e, state);
}

static void JNICALL n_send_packet(JNIEnv *env, jclass c, jint dim, jint id, jint packet, jbyteArray data, jboolean self) {
    Entity *e = entity_of(dim, 0, id);
    Buf b = {0};
    jsize n;
    (void)c;
    if (!e || !data || packet < 0) return;
    n = (*env)->GetArrayLength(env, data);
    buf_reserve(&b, (size_t)n + 1);
    (*env)->GetByteArrayRegion(env, data, 0, n, (jbyte *)b.data);
    b.len = (size_t)n;
    sv_track_send_to_tracking(e, packet, &b, self ? 1 : 0);
    buf_free(&b);
}

static jintArray JNICALL n_tracking_players(JNIEnv *env, jclass c, jint dim, jint id) {
    Entity *e = entity_of(dim, 0, id);
    jint ids[64];
    int n = 0;
    jintArray a;
    (void)c;
    if (e) {
        for (int i = 0; i < g_server.player_count && n < 64; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (sp && sp->p && &sp->p->e != e && sv_track_is_tracking(sp, e)) ids[n++] = sp->p->e.id;
        }
    }
    a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, ids);
    return a;
}

/* ---- the parts of a multi-part entity (IEntityMultiPart.getParts: the dragon's, the hydra's heads, the naga's
 * segments). Vanilla's parts are no entities of the world's list, but the world's entity lookups find them: their
 * ids follow their parent's (the parent's type reserves them: entity_reserve_ids), a player's crosshair picks one,
 * the player's attack names its id and lands on it, an arrow hits it, and it hands the damage to its parent
 * (MultiPartEntityPart.attackEntityFrom -> attackEntityFromPart). Here each part is an engine entity of its own
 * type (forge:part) on both sides, not saved, not tracked (each side's Java places its own copy's parts, as
 * vanilla's client does), whose box is the Java part's; its damage goes to the Java part of its parent. */
static const EntityType *g_part_type;

static Entity *part_parent(Entity *part) {
    SimState *st = (SimState *)part->forge;
    Entity *p = st && st->parent > 0 && part->world ? world_entity_by_id(part->world, st->parent) : NULL;
    return p && !p->isDead && is_sim(p) && p->type != g_part_type ? p : NULL;
}

static void part_tick(Entity *e) { if (!part_parent(e)) e->isDead = 1; }
static int part_collidable(const Entity *e) { return !e->isDead; }

static int part_attack_from(Entity *e, const DamageSource *s, float amount) {
    Entity *p = part_parent(e);
    SimState *st = (SimState *)e->forge;
    int a, b, f;
    double r;
    if (!p || !st) return 0;
    source_args(s, &a, &b, &f);
    r = sim_call(p, SV_PART_ATTACK, a, b, f, amount, st->part_index, 0, s && s->name ? s->name : "generic");
    return !isnan(r) && r != 0;
}

static const EntityVT PART_VT = {
    .tick = part_tick,
    .attack_from = part_attack_from,
    .can_be_collided_with = part_collidable,
};

static void JNICALL n_parts(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jdoubleArray boxes) {
    World *w = world_of(dim, remote);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    jdouble v[6 * 64];
    jsize n;
    (void)c;
    if (!e || !boxes || !g_part_type) return;
    n = (*env)->GetArrayLength(env, boxes) / 6;
    if (n > 64) n = 64;
    (*env)->GetDoubleArrayRegion(env, boxes, 0, n * 6, v);
    for (int i = 0; i < n; i++) {
        int pid = id + 1 + i;
        Entity *p = world_entity_by_id(w, pid);
        if (p && p->type != g_part_type) continue;          /* the id is someone else's: no part there */
        if (!p) {
            p = entity_create(w, g_part_type);
            if (!p) continue;
            SimState *st = sim_state(p);
            st->parent = id;
            st->part_index = i;
            world_add_entity_id(w, p, pid);
        }
        if (p->isDead) continue;
        double *b = &v[i * 6];
        float pw = (float)(b[3] - b[0]), ph = (float)(b[4] - b[1]);
        if (pw > 0.0f && ph > 0.0f && (pw != p->width || ph != p->height)) entity_set_size(p, pw, ph);
        entity_set_position(p, (b[0] + b[3]) * 0.5, b[1], (b[2] + b[5]) * 0.5);
        p->bb = (AABB){b[0], b[1], b[2], b[3], b[4], b[5]};
        entity_grid_update(p);
    }
    for (int i = n; i < 64; i++) {                            /* parts the entity no longer has */
        Entity *p = world_entity_by_id(w, id + 1 + i);
        if (!p || p->type != g_part_type) break;
        p->isDead = 1;
    }
}

static jint JNICALL n_boss_bar(JNIEnv *env, jclass c, jint op, jint handle, jint player, jstring name, jfloat percent, jint color,
                               jint overlay, jint flags, jboolean visible) {
    (void)env; (void)c; (void)op; (void)handle; (void)player; (void)name; (void)percent; (void)color; (void)overlay; (void)flags;
    (void)visible;
    return 0;
}

static void JNICALL n_spawn_point(JNIEnv *env, jclass c, jint dim, jint id, jint x, jint y, jint z, jboolean forced, jboolean clear,
                                  jint spawn_dim) {
    World *w = world_of(dim, 0);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    Player *p;
    (void)env; (void)c;
    if (!e || e->kind != ENT_PLAYER || !e->player || spawn_dim != 0) return;
    p = e->player;
    if (clear) { p->has_spawn = 0; p->spawn_forced = 0; return; }
    p->spawn_x = x; p->spawn_y = y; p->spawn_z = z;
    p->spawn_forced = forced ? 1 : 0;
    p->has_spawn = 1;
}

/* PlayerInteractionManager.tryHarvestBlock: the engine's player breaks it (the break event, drops, tool wear) */
static jboolean JNICALL n_harvest(JNIEnv *env, jclass c, jint dim, jint id, jint x, jint y, jint z) {
    World *w = world_of(dim, 0);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    (void)env; (void)c;
    if (!e || e->kind != ENT_PLAYER || !e->player) return JNI_FALSE;
    return player_destroy_block(e->player, x, y, z) ? JNI_TRUE : JNI_FALSE;
}

/* World.spawnEntity of one of vanilla's classes a mod made (a falling block, an arrow): the engine's entity of that
 * type, made from what the object's writeToNBT says, so it flies or falls as the engine's own */
void projectile_set_shooter(Entity *e, Entity *shooter);    /* projectiles.c */

static jint JNICALL n_spawn_nbt(JNIEnv *env, jclass c, jint dim, jbyteArray data, jint owner) {
    World *w = world_of(dim, 0);
    Nbt *t;
    Entity *e;
    (void)c;
    if (!w || !data) return -1;
    t = fj_nbt_from_java(env, data);
    if (!t) return -1;
    e = entity_create_from_nbt(w, t, 1);
    nbt_free(t);
    if (e && owner >= 0) projectile_set_shooter(e, world_entity_by_id(w, owner));
    return e && !e->isDead ? e->id : -1;
}

/* a vanilla packet a mod made, to one of the server's players (NetHandlerPlayServer.sendPacket) */
static jboolean JNICALL n_send_to(JNIEnv *env, jclass c, jint player, jint packet, jbyteArray data) {
    Buf b = {0};
    jsize n;
    ServerPlayer *sp = NULL;
    (void)c;
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i] && g_server.players[i]->p && g_server.players[i]->p->e.id == player) sp = g_server.players[i];
    if (!sp || !data || packet < 0) return JNI_FALSE;
    n = (*env)->GetArrayLength(env, data);
    buf_reserve(&b, (size_t)n + 1);
    (*env)->GetByteArrayRegion(env, data, 0, n, (jbyte *)b.data);
    b.len = (size_t)n;
    sv_pkt(sp, packet, &b);
    return JNI_TRUE;
}

static jlong JNICALL n_world_info_field(JNIEnv *env, jclass c, jint dim, jboolean remote, jstring key, jboolean set, jlong value) {
    World *w = world_of(dim, remote);
    char k[64];
    int *f = NULL;
    (void)c;
    if (!w) return 0;
    fj_cstr(env, key, k, sizeof k);
    {   /* the 64-bit ones: the times, and the spawn (WorldInfo.setWorldTime / setSpawn) */
        int64_t *f64 = !strcmp(k, "world_time") ? &w->info.world_time : !strcmp(k, "total_time") ? &w->info.total_time : NULL;
        if (f64) { if (set && !remote) *f64 = value; return *f64; }
        int *fs = !strcmp(k, "spawn_x") ? &w->info.spawn_x : !strcmp(k, "spawn_y") ? &w->info.spawn_y : !strcmp(k, "spawn_z") ? &w->info.spawn_z : NULL;
        if (fs) { if (set && !remote) *fs = (int)value; return *fs; }
    }
    if (!strcmp(k, "raining")) f = &w->info.raining;
    else if (!strcmp(k, "thundering")) f = &w->info.thundering;
    else if (!strcmp(k, "rain_time")) f = &w->info.rain_time;
    else if (!strcmp(k, "thunder_time")) f = &w->info.thunder_time;
    else if (!strcmp(k, "clear_weather_time")) f = &w->info.clear_weather_time;
    /* read only: WorldInfo.areCommandsAllowed, isMapFeaturesEnabled, isDifficultyLocked, isInitialized */
    else if (!strcmp(k, "allow_commands")) return w->info.allow_commands;
    else if (!strcmp(k, "map_features")) return w->info.map_features;
    else if (!strcmp(k, "difficulty_locked")) return w->info.difficulty_locked;
    else if (!strcmp(k, "initialized")) return w->info.initialized;
    if (!f) return 0;
    if (set && !remote) *f = (int)value;
    return *f;
}

void player_set_active_hand(Entity *player, int hand);     /* item_use.c */

static void JNICALL n_client_use(JNIEnv *env, jclass c, jint id, jint dim, jint hand) {
    Entity *e = entity_of(dim, 1, id);
    (void)env; (void)c;
    if (e && e->kind == ENT_PLAYER && e->player) player_set_active_hand(e, hand);
}

/* ---- advancements (slopcraft.forge.Advancements) */
static Player *served_player(int id) {
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i] && g_server.players[i]->p && g_server.players[i]->p->e.id == id) return g_server.players[i]->p;
    return NULL;
}

/* the records of a list of advancements: "id\tparent\tcriterion,...\tgroup;group" each, then
 * "C\tid\tcriterion\ttrigger\tjson" for every criterion whose trigger is a mod's */
static jobjectArray adv_records(JNIEnv *env, Advancement **list, int n) {
    int rows = n;
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray out;
    for (int i = 0; i < n; i++) {
        Advancement *a = list[i];
        for (int k = 0; a && k < a->criteria_count; k++) if (a->criteria[k].mod_trigger) rows++;
    }
    out = (*env)->NewObjectArray(env, rows, sc, NULL);
    if (!out) return NULL;
    int r = 0;
    for (int i = 0; i < n; i++) {
        Advancement *a = list[i];
        Buf b = {0};
        char tmp[256];
        if (!a) continue;
        snprintf(tmp, sizeof tmp, "%s\t%s\t", a->id, a->parent ? a->parent->id : "");
        buf_push(&b, tmp, strlen(tmp));
        for (int k = 0; k < a->criteria_count; k++) {
            if (k) buf_push(&b, ",", 1);
            buf_push(&b, a->criteria[k].name, strlen(a->criteria[k].name));
        }
        buf_push(&b, "\t", 1);
        for (int g = 0; g < a->requirement_count; g++) {
            if (g) buf_push(&b, ";", 1);
            for (int k = 0; k < a->requirement_len[g]; k++) {
                const char *nm = a->criteria[a->requirements[g][k]].name;
                if (k) buf_push(&b, ",", 1);
                buf_push(&b, nm, strlen(nm));
            }
        }
        buf_push(&b, "", 1);
        jstring s = fj_str(env, (const char *)b.data);
        buf_free(&b);
        (*env)->SetObjectArrayElement(env, out, r++, s);
        if (s) (*env)->DeleteLocalRef(env, s);
        for (int k = 0; k < a->criteria_count; k++) {
            AdvCriterion *cr = &a->criteria[k];
            if (!cr->mod_trigger) continue;
            size_t len = strlen(a->id) + strlen(cr->name) + strlen(cr->mod_trigger) + strlen(cr->mod_conditions) + 8;
            char *line = xmalloc(len);
            snprintf(line, len, "C\t%s\t%s\t%s\t%s", a->id, cr->name, cr->mod_trigger, cr->mod_conditions);
            s = fj_str(env, line);
            free(line);
            (*env)->SetObjectArrayElement(env, out, r++, s);
            if (s) (*env)->DeleteLocalRef(env, s);
        }
    }
    return out;
}

/* the server's AdvancementList (AdvancementManager.ADVANCEMENT_LIST) */
static jobjectArray JNICALL n_advancements(JNIEnv *env, jclass c) {
    int n = adv_count();
    Advancement **list = xcalloc((size_t)n + 1, sizeof(Advancement *));
    (void)c;
    for (int i = 0; i < n; i++) list[i] = adv_at(i);
    jobjectArray out = adv_records(env, list, n);
    free(list);
    return out;
}

/* the client's own AdvancementList (ClientAdvancementManager: what SPacketAdvancementInfo sent; client thread) */
static jobjectArray JNICALL n_client_advancements(JNIEnv *env, jclass c) {
    Advancement **list = NULL;
    int n = adv_visible_list(&list);
    (void)c;
    jobjectArray out = adv_records(env, list, n);
    free(list);
    return out;
}
static jint JNICALL n_client_adv_generation(JNIEnv *env, jclass c) { (void)env; (void)c; return (jint)adv_client_generation(); }

static jboolean JNICALL n_adv_grant(JNIEnv *env, jclass c, jint player, jstring id, jstring crit, jboolean grant) {
    char i[128], k[128];
    Player *p = served_player(player);
    Advancement *a;
    (void)c;
    if (!p || !grant) return JNI_FALSE;
    a = adv_get(fj_cstr(env, id, i, sizeof i));
    return a && adv_grant(p, a, fj_cstr(env, crit, k, sizeof k)) ? JNI_TRUE : JNI_FALSE;
}

/* player -1: the client's own progress (ClientAdvancementManager: what the server's SPacketAdvancementInfo said,
 * on the client's own list of advancements - [adv] advancements.c keeps it apart from the server's) */
static jobjectArray JNICALL n_adv_done(JNIEnv *env, jclass c, jint player, jstring id) {
    char i[128];
    Player *p = player < 0 ? NULL : served_player(player);     /* -1: the client's own progress */
    fj_cstr(env, id, i, sizeof i);
    Advancement *a = player < 0 ? adv_client_get(i) : adv_get(i);
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    int n = 0;
    (void)c;
    if ((!p && player >= 0) || !a) return (*env)->NewObjectArray(env, 0, sc, NULL);
#define ADV_GOT(k) (player < 0 ? a->got[k] != 0 : adv_player_obtained(p, a, (k), NULL))
    for (int k = 0; k < a->criteria_count; k++) if (ADV_GOT(k)) n++;
    jobjectArray out = (*env)->NewObjectArray(env, n, sc, NULL);
    n = 0;
    for (int k = 0; out && k < a->criteria_count; k++) {
        if (!ADV_GOT(k)) continue;
        jstring s = fj_str(env, a->criteria[k].name);
        (*env)->SetObjectArrayElement(env, out, n++, s);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    return out;
}

#undef ADV_GOT

/* [adv] advancements.c made its list again (a world's own advancements, /reload): the mod's view of it (vanilla's
 * Advancement objects, the listeners of the mods' own triggers) is made again too */
static jmethodID m_adv_reloaded;
static void adv_reloaded(void) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_adv_reloaded) return;
    jclass adv = (*env)->FindClass(env, "slopcraft/forge/Advancements");
    if (adv) {
        mods_lock_forge();
        (*env)->CallStaticVoidMethod(env, adv, m_adv_reloaded);
        fj_check(env, "Advancements.reloaded");
        mods_unlock();
        (*env)->DeleteLocalRef(env, adv);
    } else fj_check(env, "Advancements");
}

static jmethodID m_adv_completed;
static void adv_completed(Player *p, Advancement *a) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_adv_completed || !p || !p->e.world || !a) return;
    jstring s = fj_str(env, a->id);
    jclass adv = (*env)->FindClass(env, "slopcraft/forge/Advancements");
    if (adv && s) {
        mods_lock();
        (*env)->CallStaticVoidMethod(env, adv, m_adv_completed, (jint)p->e.id, (jint)p->e.world->dimension, s);
        fj_check(env, "Advancements.completed");
        mods_unlock();
    } else fj_check(env, "Advancements");
    if (s) (*env)->DeleteLocalRef(env, s);
    if (adv) (*env)->DeleteLocalRef(env, adv);
}

/* ------------------------------------------------------------------ the mods' potions (slopcraft.forge.Potions)
 * A Forge mod's Potion is an effect of the engine's like vanilla's (entity.h ModPotionHooks): it counts down on the
 * entity, goes to the client in SPacketEntityEffect, is saved and shown, and what it is and does is the mod's
 * object: isReady and performEffect each tick, its attribute modifiers on the engine's attributes, its own HUD and
 * inventory drawing. The table is read once the mods have registered theirs. */

typedef struct { int known, color, bad, good, instant, icon; char key[96], name[96]; } ModPot;
static ModPot g_pots[256];
static jclass g_potions;
static jmethodID m_pot_table, m_pot_ready, m_pot_perform, m_pot_attrs, m_pot_draw;

static void pots_load(JNIEnv *env) {
    jobjectArray t;
    jsize n;
    if (!g_potions || !m_pot_table) return;
    t = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_potions, m_pot_table);
    if (fj_check(env, "Potions.table") || !t) return;
    memset(g_pots, 0, sizeof g_pots);
    n = (*env)->GetArrayLength(env, t);
    for (jsize i = 0; i < n; i++) {
        char line[320];
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, t, i);
        int id = 0, color = 0, bad = 0, good = 0, instant = 0, icon = -1;
        char key[96] = "", name[96] = "";
        fj_cstr(env, s, line, sizeof line);
        if (s) (*env)->DeleteLocalRef(env, s);
        /* id name key color bad good instant icon, tab-separated */
        if (sscanf(line, "%d\t%95[^\t]\t%95[^\t]\t%d\t%d\t%d\t%d\t%d", &id, name, key, &color, &bad, &good, &instant, &icon) != 8) continue;
        if ((id > 0 && id < EFF_COUNT) || id < 0 || id > 255) continue;     /* 0: Forge gives it to the first */
        g_pots[id].known = 1;
        g_pots[id].color = color; g_pots[id].bad = bad; g_pots[id].good = good; g_pots[id].instant = instant; g_pots[id].icon = icon;
        snprintf(g_pots[id].key, sizeof g_pots[id].key, "%s", key);
        snprintf(g_pots[id].name, sizeof g_pots[id].name, "%s", name);
    }
    (*env)->DeleteLocalRef(env, t);
}

static int pot_known(int p) { return p >= 0 && p < 256 && g_pots[p].known; }
static int pot_by_name(const char *n) {
    for (int i = 0; i < 256; i++) if (g_pots[i].known && !strcmp(g_pots[i].name, n)) return i;
    return -1;
}
static const char *pot_key(int p) { return g_pots[p].key; }
static const char *pot_name(int p) { return g_pots[p].name; }
static int pot_color(int p) { return g_pots[p].color; }
static int pot_bad(int p) { return g_pots[p].bad; }
static int pot_good(int p) { return g_pots[p].good; }
static int pot_instant(int p) { return g_pots[p].instant; }
static int pot_icon(int p) { return g_pots[p].icon; }

static int pot_ready(int p, int duration, int amp) {
    JNIEnv *env = fj_get_env();
    jboolean r;
    if (!env || !m_pot_ready) return 0;
    mods_lock_forge();
    r = (*env)->CallStaticBooleanMethod(env, g_potions, m_pot_ready, (jint)p, (jint)duration, (jint)amp);
    if (fj_check(env, "Potions.ready")) r = JNI_FALSE;
    mods_unlock();
    return r == JNI_TRUE;
}

static void pot_perform(Entity *e, int p, int amp) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_pot_perform || !e->world) return;
    mods_lock();
    (*env)->CallStaticVoidMethod(env, g_potions, m_pot_perform, (jint)p, (jint)e->world->dimension,
                                 e->world->is_remote ? JNI_TRUE : JNI_FALSE, (jint)e->id, (jint)amp);
    fj_check(env, "Potions.perform");
    mods_unlock();
}

static void pot_attrs(Entity *e, int p, int amp, int apply) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_pot_attrs || !e->world) return;
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_potions, m_pot_attrs, (jint)p, (jint)e->world->dimension, (jint)e->id, (jint)amp,
                                 apply ? JNI_TRUE : JNI_FALSE);
    fj_check(env, "Potions.attributes");
    mods_unlock();
}

static void pot_draw(int p, int duration, int amp, int ambient, int x, int y, float alpha, int inventory) {
    JNIEnv *env = fj_get_env();
    jobjectArray res;
    if (!env || !m_pot_draw) return;
    mods_lock_forge();
    res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_potions, m_pot_draw, (jint)p, (jint)duration, (jint)amp,
                                                       ambient ? JNI_TRUE : JNI_FALSE, (jint)x, (jint)y, (jfloat)alpha,
                                                       inventory ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    if (fj_check(env, "Potions.draw") || !res) return;
    forge_gui_replay(env, res, 1);
    (*env)->DeleteLocalRef(env, res);
}

static const ModPotionHooks POT_HOOKS = {
    pot_known, pot_by_name, pot_key, pot_color, pot_bad, pot_good, pot_instant, pot_icon, pot_ready, pot_perform, pot_attrs,
    pot_draw, NULL,   /* affectEntity: performEffect (luareg added the member) */
    pot_name,         /* r4: the world's potion map names a Forge mod's potion by it */
};

/* EntityLivingBase: one of a potion's attribute modifiers on the engine's attribute (IAttribute's name) */
static void JNICALL n_attr_modifier(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring attr, jlong most,
                                    jlong least, jstring name, jdouble amount, jint op, jboolean apply) {
    Entity *e = entity_of(dim, remote, id);
    char a[96], nm[128];
    int ai;
    (void)c;
    if (!e || !e->lv) return;
    ai = attribute_by_name(fj_cstr(env, attr, a, sizeof a));
    if (ai < 0) return;
    living_remove_modifier(e, ai, (int64_t)most, (int64_t)least);
    if (apply) living_add_modifier(e, ai, (int64_t)most, (int64_t)least, fj_cstr(env, name, nm, sizeof nm), amount, op, 1);
}

/* advancements.c: a mod advancement's Forge "conditions" (slopcraft.forge.Advancements.conditions) */
static jmethodID m_adv_conditions;
static int adv_conditions(const char *ns, const char *json) {
    JNIEnv *env = fj_get_env();
    jclass adv;
    jstring a, b;
    jint r = 1;
    if (!env || !m_adv_conditions) return 1;
    adv = (*env)->FindClass(env, "slopcraft/forge/Advancements");
    a = fj_str(env, ns);
    b = fj_str(env, json);
    if (adv && a && b) {
        mods_lock_forge();
        r = (*env)->CallStaticIntMethod(env, adv, m_adv_conditions, a, b);
        if (fj_check(env, "Advancements.conditions")) r = -1;
        mods_unlock();
    } else fj_check(env, "Advancements");
    if (a) (*env)->DeleteLocalRef(env, a);
    if (b) (*env)->DeleteLocalRef(env, b);
    if (adv) (*env)->DeleteLocalRef(env, adv);
    return (int)r;
}

/* ------------------------------------------------------------------ the mods' enchantments (slopcraft.forge.Enchantments)
 * [r4] A Forge mod's Enchantment is one of the engine's (mods_reg.h ModEnchDef, java set): it is in the registry's
 * order at the id Forge gave it, and the enchanting table, the anvil, the loot functions, the villagers' books,
 * /enchant and combat find it there as they find vanilla's and the Lua mods'. Its fixed properties are read once the
 * mods have registered; what its class decides is asked of the object each time. */
static jclass g_enchs_cls;
static jmethodID m_en_table, m_en_ability, m_en_apply, m_en_together, m_en_type, m_en_damage, m_en_prot, m_en_effect;

static int en_ability(int id, int level, int max) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_en_ability) return 0;
    mods_lock_forge();
    jint r = (*env)->CallStaticIntMethod(env, g_enchs_cls, m_en_ability, (jint)id, (jint)level, (jint)max);
    if (fj_check(env, "Enchantments.enchantability")) r = 0;
    mods_unlock();
    return (int)r;
}

static int en_apply(int id, const ItemStack *st, int table) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_en_apply) return 0;
    jbyteArray a = stack_bytes(env, st);
    mods_lock_forge();
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_enchs_cls, m_en_apply, (jint)id, a, table ? JNI_TRUE : JNI_FALSE);
    if (fj_check(env, "Enchantments.canApply")) r = JNI_FALSE;
    mods_unlock();
    if (a) (*env)->DeleteLocalRef(env, a);
    return r == JNI_TRUE;
}

static int en_together(int id, int other) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_en_together) return id != other;
    mods_lock_forge();
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_enchs_cls, m_en_together, (jint)id, (jint)other);
    if (fj_check(env, "Enchantments.together")) r = (jboolean)(id != other);
    mods_unlock();
    return r == JNI_TRUE;
}

static int en_type(int id, const char *item) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_en_type) return 0;
    jstring s = fj_str(env, item);
    mods_lock_forge();
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_enchs_cls, m_en_type, (jint)id, s);
    if (fj_check(env, "Enchantments.typeCan")) r = JNI_FALSE;
    mods_unlock();
    if (s) (*env)->DeleteLocalRef(env, s);
    return r == JNI_TRUE;
}

static float en_damage(int id, int level, int attr) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_en_damage) return 0.0f;
    mods_lock_forge();
    jfloat r = (*env)->CallStaticFloatMethod(env, g_enchs_cls, m_en_damage, (jint)id, (jint)level, (jint)attr);
    if (fj_check(env, "Enchantments.damage")) r = 0.0f;
    mods_unlock();
    return (float)r;
}

static int en_prot(int id, int level, const DamageSource *s) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_en_prot || !s) return 0;
    World *w = s->source ? s->source->world : s->immediate ? s->immediate->world : NULL;
    jstring type = fj_str(env, s->name ? s->name : "generic");
    mods_lock_forge();
    jint r = (*env)->CallStaticIntMethod(env, g_enchs_cls, m_en_prot, (jint)id, (jint)level, (jint)(w ? w->dimension : 0), type,
                                         (jint)(s->immediate ? s->immediate->id : -1), (jint)(s->source ? s->source->id : -1),
                                         (jint)s->flags);
    if (fj_check(env, "Enchantments.protection")) r = 0;
    mods_unlock();
    if (type) (*env)->DeleteLocalRef(env, type);
    return (int)r;
}

static void en_effect(int id, int hurt, Entity *user, Entity *other, int level) {
    JNIEnv *env = fj_get_env();
    if (!env || !m_en_effect || !user || !user->world || user->world->is_remote) return;
    mods_lock();
    (*env)->CallStaticVoidMethod(env, g_enchs_cls, m_en_effect, (jint)id, hurt ? JNI_TRUE : JNI_FALSE,
                                 (jint)user->world->dimension, (jint)user->id, (jint)(other ? other->id : -1), (jint)level);
    fj_check(env, hurt ? "Enchantments.onUserHurt" : "Enchantments.onEntityDamaged");
    mods_unlock();
}

static const ModEnchJavaHooks ENCH_HOOKS = {en_ability, en_apply, en_together, en_type, en_damage, en_prot, en_effect};

static void enchs_load(JNIEnv *env) {
    if (!g_enchs_cls || !m_en_table) return;
    jobjectArray t = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_enchs_cls, m_en_table);
    if (fj_check(env, "Enchantments.table") || !t) return;
    jsize n = (*env)->GetArrayLength(env, t);
    for (jsize i = 0; i < n; i++) {
        char line[512], full[128], key[160];
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, t, i);
        fj_cstr(env, s, line, sizeof line);
        if (s) (*env)->DeleteLocalRef(env, s);
        ModEnchDef d;
        memset(&d, 0, sizeof d);
        int treasure = 0, curse = 0, books = 1;
        /* id name key weight type slots min max treasure curse books, tab-separated */
        if (sscanf(line, "%d	%127[^	]	%159[^	]	%d	%d	%d	%d	%d	%d	%d	%d", &d.id, full, key, &d.weight, &d.type, &d.slots,
                   &d.min_level, &d.max_level, &treasure, &curse, &books) != 11) continue;
        const char *colon = strchr(full, ':');
        if (!colon) continue;
        snprintf(d.mod, sizeof d.mod, "%.*s", (int)(colon - full), full);
        snprintf(d.name, sizeof d.name, "%s", colon + 1);
        snprintf(d.full, sizeof d.full, "%s", full);
        snprintf(d.key, sizeof d.key, "%s", key);
        if (d.type < 0) d.type = MOD_ENCH_CUSTOM_TYPE;
        d.treasure = treasure;
        d.curse = curse;
        d.allowed_on_books = books;
        const char *err = NULL;
        if (!mods_reg_ench_java(&d, &ENCH_HOOKS, &err)) log_warn("forge: enchantment %s (id %d): %s", full, d.id, err ? err : "?");
    }
    (*env)->DeleteLocalRef(env, t);
}

/* forge_main.c: the mods have loaded (their potions are registered) */
static void forge_loaded(JNIEnv *env) { pots_load(env); enchs_load(env); }

/* GameRules.addGameRule / setOrCreateGameRule on the server's World: the rule goes into the overworld's level.dat
 * (DerivedWorldInfo), where /gamerule finds it and the world saves it, as vanilla's WorldInfo keeps a mod's rule */
static void JNICALL n_game_rule_set(JNIEnv *env, jclass c, jint dim, jstring name, jstring value, jint type) {
    World *w = world_of(dim, 0);
    char k[96], v[256];
    (void)c;
    if (!w || !name || !value) return;
    commands_gamerule_define(w, fj_cstr(env, name, k, sizeof k), fj_cstr(env, value, v, sizeof v), type);
}

/* commands.c: /gamerule changed a rule (CommandGameRule.notifyGameRuleChange -> Forge's GameRuleChangeEvent) */
static jmethodID m_rule_changed;
static void rule_changed(World *w, const char *name) {
    JNIEnv *env = fj_get_env();
    jstring s;
    if (!env || !g_sim || !m_rule_changed || !w || w->is_remote) return;
    s = fj_str(env, name);
    if (!s) return;
    mods_lock();
    (*env)->CallStaticVoidMethod(env, g_sim, m_rule_changed, (jint)w->dimension, s);
    fj_check(env, "Sim.gameRuleChanged");
    mods_unlock();
    (*env)->DeleteLocalRef(env, s);
}

static const JNINativeMethod g_sim_natives[] = {
    NM("ownSim", "(III)V", n_own_sim),
    NM("attrModifier", "(IZILjava/lang/String;JJLjava/lang/String;DIZ)V", n_attr_modifier),
    NM("gameRuleSet", "(ILjava/lang/String;Ljava/lang/String;I)V", n_game_rule_set),
    NM("entitySim", "(Ljava/lang/String;Ljava/lang/String;I)V", n_entity_sim),
    NM("push", "(IZI[DLjava/lang/String;)V", n_push),
    NM("baseUpdate", "(IIZ)V", n_base_update),
    NM("damage", "(IZILjava/lang/String;IIIFZ)Z", n_damage),
    NM("death", "(IILjava/lang/String;III)Z", n_death),
    NM("related", "(IZII)I", n_related),
    NM("setRelated", "(IIII)V", n_set_related),
    NM("prop", "(IZILjava/lang/String;ZD)D", n_prop),
    NM("string", "(IZILjava/lang/String;)Ljava/lang/String;", n_string),
    NM("setString", "(IILjava/lang/String;Ljava/lang/String;)V", n_set_string),
    NM("setUuid", "(IIJJ)V", n_set_uuid),
    NM("status", "(III)V", n_status),
    NM("sendPacket", "(III[BZ)V", n_send_packet),
    NM("trackingPlayers", "(II)[I", n_tracking_players),
    NM("sendTo", "(II[B)Z", n_send_to),
    NM("parts", "(IZI[D)V", n_parts),
    NM("bossBar", "(IIILjava/lang/String;FIIIZ)I", n_boss_bar),
    NM("spawnPoint", "(IIIIIZZI)V", n_spawn_point),
    NM("harvest", "(IIIII)Z", n_harvest),
    NM("spawnNbt", "(I[BI)I", n_spawn_nbt),
    NM("worldInfo", "(IZLjava/lang/String;ZJ)J", n_world_info_field),
    NM("clientUse", "(III)V", n_client_use),
    NM("advancements", "()[Ljava/lang/String;", n_advancements),
    NM("clientAdvancements", "()[Ljava/lang/String;", n_client_advancements),
    NM("clientAdvGeneration", "()I", n_client_adv_generation),
    NM("advGrant", "(ILjava/lang/String;Ljava/lang/String;Z)Z", n_adv_grant),
    NM("advDone", "(ILjava/lang/String;)[Ljava/lang/String;", n_adv_done),
};

/* server_track.c: the tracker started or stopped sending a sim to a player (addTrackingPlayer: a boss's bar) */
static void track_hook(Entity *e, Entity *player, int add) {
    if (is_sim(e) && player) sim_call(e, SV_TRACK, player->id, add, 0, 0, 0, 0, NULL);
}

/* the client's copy of a part: it goes with its parent */
static void client_tick(Entity *e) {
    if (e->type == g_part_type) { part_tick(e); return; }
    forge_sim_client_tick(e);
}

static jmethodID m_release;
static void player_release(Entity *player) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_sim || !m_release || !player || !player->world) return;
    mods_lock();
    (*env)->CallStaticVoidMethod(env, g_sim, m_release, (jint)player->id, (jint)player->world->dimension);
    fj_check(env, "Sim.release");
    mods_unlock();
}

/* entity_net.c: a client's status for a sim (World.setEntityState's SPacketEntityStatus): its handleStatusUpdate */
static void client_status(Entity *e, int state) {
    if (is_sim(e)) sim_call(e, SV_STATUS, state, 0, 0, 0, 0, 0, NULL);
}

/* commands.c: whether a Forge mod has a command of that name (a function file naming it) */
extern int (*g_mods_command_known_hook)(const char *name);
static jclass g_cmds;
static jmethodID m_cmd_has;
static int command_known(const char *name) {
    JNIEnv *env = fj_get_env();
    jstring s;
    jboolean r;
    if (!env || !g_cmds || !m_cmd_has || !name) return 0;
    mods_lock();
    s = (*env)->NewStringUTF(env, name);
    r = s ? (*env)->CallStaticBooleanMethod(env, g_cmds, m_cmd_has, s) : JNI_FALSE;
    fj_check(env, "Commands.has");
    if (s) (*env)->DeleteLocalRef(env, s);
    mods_unlock();
    return r == JNI_TRUE;
}

void forge_sim_install(JNIEnv *env) {
    jclass nat = (*env)->FindClass(env, "slopcraft/forge/SimNative");
    jclass sim;
    if (!nat) { (*env)->ExceptionClear(env); log_info("forge: shim without simulated entities"); return; }
    if ((*env)->RegisterNatives(env, nat, g_sim_natives, (jint)(sizeof g_sim_natives / sizeof g_sim_natives[0])) != JNI_OK) {
        fj_check(env, "RegisterNatives(SimNative)");
        (*env)->DeleteLocalRef(env, nat);
        return;
    }
    (*env)->DeleteLocalRef(env, nat);
    sim = (*env)->FindClass(env, "slopcraft/forge/Sim");
    if (!sim) { fj_check(env, "finding slopcraft.forge.Sim"); return; }
    g_sim = (jclass)(*env)->NewGlobalRef(env, sim);
    (*env)->DeleteLocalRef(env, sim);
    m_tick = (*env)->GetStaticMethodID(env, g_sim, "tick", "(IIIZZ)V");
    m_virt = (*env)->GetStaticMethodID(env, g_sim, "virt", "(IIIIZIIIDDDLjava/lang/String;)D");
    m_virt_s = (*env)->GetStaticMethodID(env, g_sim, "virtS", "(IIIIZIIILjava/lang/String;)Ljava/lang/String;");
    if (!m_tick || !m_virt || !m_virt_s) { fj_check(env, "Sim methods"); g_sim = NULL; return; }
    {
        jclass cmds = (*env)->FindClass(env, "slopcraft/forge/Commands");
        if (cmds) {
            g_cmds = (jclass)(*env)->NewGlobalRef(env, cmds);
            (*env)->DeleteLocalRef(env, cmds);
            m_cmd_has = (*env)->GetStaticMethodID(env, g_cmds, "has", "(Ljava/lang/String;)Z");
            if (m_cmd_has) g_mods_command_known_hook = command_known;
        }
        fj_check(env, "Commands.has");
    }
    g_forge_sim_type_hook = sim_type;
    g_mods_entity_client_tick_hook = client_tick;
    {
        EntityType t;
        memset(&t, 0, sizeof t);
        t.legacy_id = -1;
        t.name = "forge:part";
        t.old_name = "forge.part";
        t.width = t.height = 1.0f;
        t.category = CAT_MISC;
        t.kind = ENT_MISC;
        t.flags = ETF_SIM | ETF_NO_SAVE;
        t.vt = &PART_VT;
        g_part_type = entity_type_register_mod(&t, NULL);
    }
    g_mods_entity_status_hook = client_status;
    g_mods_entity_track_hook = track_hook;
    {
        jclass adv = (*env)->FindClass(env, "slopcraft/forge/Advancements");
        m_adv_completed = adv ? (*env)->GetStaticMethodID(env, adv, "completed", "(IILjava/lang/String;)V") : NULL;
        if (m_adv_completed) g_adv_completed_hook = adv_completed;
        else fj_check(env, "Advancements.completed");
        m_adv_conditions = adv ? (*env)->GetStaticMethodID(env, adv, "conditions", "(Ljava/lang/String;Ljava/lang/String;)I") : NULL;
        if (m_adv_conditions) g_adv_conditions_hook = adv_conditions;
        else fj_check(env, "Advancements.conditions");
        m_adv_reloaded = adv ? (*env)->GetStaticMethodID(env, adv, "reloaded", "()V") : NULL;
        if (m_adv_reloaded) g_adv_reloaded_hook = adv_reloaded;
        else fj_check(env, "Advancements.reloaded");
        if (adv) (*env)->DeleteLocalRef(env, adv);
    }
    {
        jclass pc = (*env)->FindClass(env, "slopcraft/forge/Potions");
        if (pc) {
            g_potions = (jclass)(*env)->NewGlobalRef(env, pc);
            (*env)->DeleteLocalRef(env, pc);
            m_pot_table = (*env)->GetStaticMethodID(env, g_potions, "table", "()[Ljava/lang/String;");
            m_pot_ready = (*env)->GetStaticMethodID(env, g_potions, "ready", "(III)Z");
            m_pot_perform = (*env)->GetStaticMethodID(env, g_potions, "perform", "(IIZII)V");
            m_pot_attrs = (*env)->GetStaticMethodID(env, g_potions, "attributes", "(IIIIZ)V");
            m_pot_draw = (*env)->GetStaticMethodID(env, g_potions, "draw", "(IIIZIIFZ)[Ljava/lang/Object;");
            if (m_pot_table && m_pot_ready && m_pot_perform && m_pot_attrs && m_pot_draw) {
                potion_add_mod_hooks(&POT_HOOKS);      /* beside the Lua mods' potions (potion.c) */
                g_forge_loaded_hook = forge_loaded;
            } else {
                fj_check(env, "Potions");
                g_potions = NULL;
            }
        } else {
            fj_check(env, "slopcraft.forge.Potions");
        }
    }
    {   /* r4: the mods' enchantments */
        jclass ec = (*env)->FindClass(env, "slopcraft/forge/Enchantments");
        if (ec) {
            g_enchs_cls = (jclass)(*env)->NewGlobalRef(env, ec);
            (*env)->DeleteLocalRef(env, ec);
            m_en_table = (*env)->GetStaticMethodID(env, g_enchs_cls, "table", "()[Ljava/lang/String;");
            m_en_ability = (*env)->GetStaticMethodID(env, g_enchs_cls, "enchantability", "(III)I");
            m_en_apply = (*env)->GetStaticMethodID(env, g_enchs_cls, "canApply", "(I[BZ)Z");
            m_en_together = (*env)->GetStaticMethodID(env, g_enchs_cls, "together", "(II)Z");
            m_en_type = (*env)->GetStaticMethodID(env, g_enchs_cls, "typeCan", "(ILjava/lang/String;)Z");
            m_en_damage = (*env)->GetStaticMethodID(env, g_enchs_cls, "damage", "(III)F");
            m_en_prot = (*env)->GetStaticMethodID(env, g_enchs_cls, "protection", "(IIILjava/lang/String;III)I");
            m_en_effect = (*env)->GetStaticMethodID(env, g_enchs_cls, "effect", "(IZIIII)V");
            if (!m_en_table || !m_en_ability || !m_en_apply || !m_en_together || !m_en_type || !m_en_damage || !m_en_prot || !m_en_effect) {
                fj_check(env, "Enchantments");
                g_enchs_cls = NULL;
                m_en_table = NULL;
            } else if (!g_forge_loaded_hook) g_forge_loaded_hook = forge_loaded;
        } else {
            fj_check(env, "slopcraft.forge.Enchantments");   /* an older jar: the mods' enchantments stay Java's alone */
        }
    }
    m_rule_changed = (*env)->GetStaticMethodID(env, g_sim, "gameRuleChanged", "(ILjava/lang/String;)V");
    if (m_rule_changed) g_mods_forge_gamerule_changed = rule_changed;   /* [luaevents] mods.c owns the engine's */
    else fj_check(env, "Sim.gameRuleChanged");
    m_release = (*env)->GetStaticMethodID(env, g_sim, "release", "(II)V");
    if (m_release) g_mods_player_release_hook = player_release;
    else fj_check(env, "Sim.release");
}
