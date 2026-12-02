/* forge_bridge.c - the engine half of the Forge layer's bridge: what a Forge mod's Java code reaches the game
 * through (the natives of slopcraft.forge.NativeBridge), and what the game calls a Forge mod's Java overrides
 * through (the static methods of slopcraft.forge.Bridge).
 *
 * THE SHAPE. The Java side runs the real, Forge-patched vanilla and Forge bytecode for everything that is not game
 * state (java/tools/ShimGen.java decides which is which). Game state - the world, its entities, the players, the
 * screens - lives here, in the engine, and nowhere else: a Forge mod's World or Entity object is a view onto it,
 * whose methods come here. So there is one world and one simulation, and the mod's Java adds behaviour on top.
 *
 * REGISTRATION. A Forge mod's blocks, items, entities and dimensions go into the same registries a Lua mod's do
 * (mods.h), with the definition's "java" field holding the handle Registrar knows the Java object by. They arrive
 * after the engine's own registries are built, so NativeBridge.flush registers them late (mods_flush_late).
 * Blocks keep the id Forge's registry gave them, so a block state is the same number on both sides; items do not
 * need to (an item crosses the boundary by id through Registrar's two-way map, which it builds from names).
 *
 * THREADING. Two threads call in: the client's (the one the JVM was created on) for everything remote - screens,
 * drawing, the client's copy of the world - and the integrated server's (attached by fj_get_env the first time it
 * calls) for everything on the logical server - item use, entity ticks, containers. The two never touch the same
 * engine state here: a remote world is the client's, a server world the server's (world_of), and the Java side
 * keeps its per-thread state apart the same way (Peers is locked, Guis keeps windows and screens separately).
 *
 * FAILURE. A Java exception in a callback is logged with its stack trace and the callback answers as if the mod
 * had not overridden anything; it is never propagated into the engine (fj_check). */
#include "forge_internal.h"
#include "../forge.h"
#include "../mods.h"
#include "../mods_reg.h"   /* r4: the Forge mods' enchantments in the engine's registry (forge_sim.inc) */
#include "../world.h"
#include "../entity.h"
#include "../entity_internal.h"
#include "../block.h"
#include "../item.h"
#include "../crafting.h"
#include "../player.h"
#include "../game.h"
#include "../gui.h"
#include "../server.h"
#include "../events.h"
#include "../gui_container.h"
#include "../textures.h"
#include "../model.h"
#include "../assets.h"
#include "../platform.h"
#include "../net.h"
#include "../gen_biome.h"
#include "../render_shader.h"   /* gl_caps / gl_proc_checked */
#include "../server_internal.h"
#include <jvmti.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The client's thread is the one that is not the integrated server's: screens and sounds belong to it. */
static int forge_on_client_thread(void) { return !g_server.thread || !net_thread_is_current(g_server.thread); }

static jclass g_bridge;                                     /* slopcraft.forge.Bridge, a global ref */
static jmethodID m_item_use, m_block_drop, m_entity_created, m_entity_tick;
static jmethodID m_block_drop_chance, m_block_harvest;

/* ------------------------------------------------------------------ worlds and entities, by what Java calls them */

/* A World as the Java side names it: its dimension, and whether it is the client's copy (World.isRemote). The
 * client keeps one dimension loaded, the server every one a player is in. */
static World *world_of(int dim, int remote) {
    if (remote) return g_game.world && g_game.world->dimension == dim ? g_game.world : NULL;
    return sv_world(dim);
}

static Entity *entity_of(int dim, int remote, int id) {
    World *w = world_of(dim, remote);
    return w ? world_entity_by_id(w, id) : NULL;
}

/* ------------------------------------------------------------------ natives: registration */

static char *jcopy(JNIEnv *env, jstring s, char *buf, size_t n) { return fj_cstr(env, s, buf, n); }

static jboolean JNICALL n_add_block(JNIEnv *env, jclass c, jstring mod, jstring name, jint want_id, jfloat hardness,
                                    jfloat resistance, jint light, jstring material, jstring sound, jint shape,
                                    jint handle, jstring tab, jstring props, jint callbacks, jint tick_rate) {
    ModBlockDef d;
    char mat[64], snd[64];
    const char *err = NULL;
    (void)c;
    memset(&d, 0, sizeof d);
    jcopy(env, mod, d.mod, sizeof d.mod);
    jcopy(env, name, d.name, sizeof d.name);
    jcopy(env, tab, d.tab, sizeof d.tab);
    jcopy(env, material, mat, sizeof mat);
    jcopy(env, sound, snd, sizeof snd);
    snprintf(d.texture, sizeof d.texture, "%s", d.name);
    d.hardness = hardness;
    d.resistance = resistance;
    d.light = light < 0 ? 0 : light > 15 ? 15 : light;
    d.opaque = (shape & 1) != 0;        /* isOpaqueCube of the default state */
    d.partial = (shape & 2) == 0;       /* isFullCube */
    d.leaves = (shape & 4) != 0;        /* a BlockLeaves */
    d.wood = (shape & 8) != 0;          /* Block.isWood */
    if (shape & 16) d.light_opacity = ((shape >> 8) & 255) + 1;   /* Block.lightOpacity */
    d.material = mods_material_index(mat);
    if (d.material < 0) d.material = mods_material_index("rock");
    d.sound = mods_sound_index(snd);
    if (d.sound < 0) d.sound = mods_sound_index("stone");
    d.drop_count = 1;
    d.want_id = want_id > 0 && want_id < 4096 ? want_id : 0;
    d.java = handle;
    /* slopcraft.forge.Blocks: the synthetic meta property of a multi-state block, and what its class overrides */
    jcopy(env, props, d.props, sizeof d.props);
    d.callbacks = (uint32_t)callbacks;
    d.tick_rate = tick_rate;
    if (!mods_queue_block(&d, &err)) { log_warn("forge: block %s:%s not registered: %s", d.mod, d.name, err); return JNI_FALSE; }
    return JNI_TRUE;
}

/* slopcraft.forge.Blocks.pushExtra: a Forge block's properties as vanilla's code asks them, per-metadata flags, fluid */
static void JNICALL n_block_extra(JNIEnv *env, jclass c, jint id, jstring props, jstring values, jintArray flags, jint fluid) {
    char *ps = NULL, *vs = NULL;
    jint f[16] = {0};
    int fl[16];
    (void)c;
    if (props) {
        jsize n = (*env)->GetStringUTFLength(env, props);
        ps = xmalloc((size_t)n + 1);
        fj_cstr(env, props, ps, (size_t)n + 1);
    }
    if (values) {
        jsize n = (*env)->GetStringUTFLength(env, values);
        vs = xmalloc((size_t)n + 1);
        fj_cstr(env, values, vs, (size_t)n + 1);
    }
    if (flags && (*env)->GetArrayLength(env, flags) >= 16) (*env)->GetIntArrayRegion(env, flags, 0, 16, f);
    for (int i = 0; i < 16; i++) fl[i] = f[i];
    mods_block_extra(id, ps, vs, fl, fluid);
    free(ps);
    free(vs);
}

/* Item.getSubItems of a Forge item: its creative entries (damage, and the tag as raw NBT, or null) */
static void JNICALL n_creative_subtypes(JNIEnv *env, jclass c, jint item, jintArray damages, jobjectArray tags) {
    jsize n = damages ? (*env)->GetArrayLength(env, damages) : 0;
    int *dmg;
    Nbt **tg;
    (void)c;
    if (n <= 0) {                           /* none: the item is not on its tab (IndustrialCraft's hidden blocks) */
        mods_creative_subtypes(item, 0, NULL, NULL);
        return;
    }
    dmg = xmalloc(sizeof *dmg * (size_t)n);
    tg = xcalloc((size_t)n, sizeof *tg);
    (*env)->GetIntArrayRegion(env, damages, 0, n, (jint *)dmg);
    for (jsize i = 0; tags && i < n; i++) {
        jbyteArray b = (jbyteArray)(*env)->GetObjectArrayElement(env, tags, i);
        if (!b) continue;
        jsize len = (*env)->GetArrayLength(env, b);
        jbyte *p = (*env)->GetByteArrayElements(env, b, NULL);
        if (p) { tg[i] = nbt_parse((const uint8_t *)p, (size_t)len); (*env)->ReleaseByteArrayElements(env, b, p, JNI_ABORT); }
        (*env)->DeleteLocalRef(env, b);
    }
    mods_creative_subtypes(item, (int)n, dmg, tg);
    for (jsize i = 0; i < n; i++) nbt_free(tg[i]);
    free(tg);
    free(dmg);
}

static jboolean JNICALL n_add_item(JNIEnv *env, jclass c, jstring mod, jstring name, jint max_stack, jstring block,
                                   jint handle, jstring tab, jint max_damage, jboolean has_subtypes) {
    ModItemDef d;
    char bname[160];
    const char *err = NULL;
    (void)c;
    memset(&d, 0, sizeof d);
    jcopy(env, mod, d.mod, sizeof d.mod);
    jcopy(env, name, d.name, sizeof d.name);
    jcopy(env, tab, d.tab, sizeof d.tab);
    jcopy(env, block, bname, sizeof bname);
    d.max_damage = max_damage;
    d.has_subtypes = has_subtypes ? 1 : 0;
    snprintf(d.texture, sizeof d.texture, "%s", d.name);
    d.max_stack = max_stack > 0 && max_stack <= 64 ? max_stack : 64;
    d.block_id = -1;
    if (bname[0]) {
        const Block *b = block_by_name(bname);
        if (b) d.block_id = b->id;
        else if ((d.block_id = mods_queued_block_id(bname)) < 0)   /* queued with it, registered at the same flush */
            log_warn("forge: item %s:%s places %s, which is not a block the engine has", d.mod, d.name, bname);
    }
    d.java = handle;
    d.has_use = 1;
    if (!mods_queue_item(&d, &err)) { log_warn("forge: item %s:%s not registered: %s", d.mod, d.name, err); return JNI_FALSE; }
    return JNI_TRUE;
}

static jboolean JNICALL n_add_entity(JNIEnv *env, jclass c, jstring mod, jstring name, jstring base, jstring texture,
                                     jstring old_name, jfloat w,
                                     jfloat h, jstring category, jint egg1, jint egg2, jint handle) {
    ModEntityDef d;
    char cat[32];
    const char *err = NULL;
    (void)c;
    memset(&d, 0, sizeof d);
    jcopy(env, mod, d.mod, sizeof d.mod);
    jcopy(env, name, d.name, sizeof d.name);
    jcopy(env, base, d.base, sizeof d.base);
    jcopy(env, texture, d.texture, sizeof d.texture);   /* "ns:textures/entity/x.png" from the mod's renderer, or "" */
    jcopy(env, old_name, d.old_name, sizeof d.old_name); /* EntityEntry.getName: entity.<it>.name */
    jcopy(env, category, cat, sizeof cat);
    d.width = w;
    d.height = h;
    d.category = mods_category_index(cat);
    if (d.category < 0) d.category = mods_category_index("creature");
    d.egg_primary = egg1;
    d.egg_secondary = egg2;
    d.java = handle;
    if (!mods_queue_entity(&d, &err)) { log_warn("forge: entity %s:%s not registered: %s", d.mod, d.name, err); return JNI_FALSE; }
    return JNI_TRUE;
}

/* A Forge biome (Biome registry, a mod's): its name, climate and colours for the engine (gen_biome_register_mod) */
static void JNICALL n_add_biome(JNIEnv *env, jclass c, jint id, jstring name, jstring registry_name, jfloat temperature,
                                jfloat rainfall, jint water, jint grass, jint foliage, jboolean snow, jboolean rain) {
    char n[64], r[96];
    (void)c;
    gen_biome_register_mod(id, jcopy(env, name, n, sizeof n), temperature, rainfall, water, grass, foliage, snow, rain);
    gen_biome_set_mod_registry_name(id, jcopy(env, registry_name, r, sizeof r));
}

static jint JNICALL n_add_dimension(JNIEnv *env, jclass c, jint id, jstring mod, jstring name, jint generator,
                                    jstring preset, jboolean has_sky, jboolean surface, jint sky, jint fog, jfloat light,
                                    jboolean respawn, jint handle) {
    ModDimensionDef d;
    const char *err = NULL;
    (void)c;
    memset(&d, 0, sizeof d);
    jcopy(env, mod, d.mod, sizeof d.mod);
    jcopy(env, name, d.name, sizeof d.name);
    if (generator == MOD_GEN_CUSTOM) jcopy(env, preset, d.generator_id, sizeof d.generator_id);   /* Worldgen's name */
    else jcopy(env, preset, d.flat_preset, sizeof d.flat_preset);
    d.id = id;
    d.generator = generator;
    d.has_sky = has_sky ? 1 : 0;
    d.surface = surface ? 1 : 0;
    d.sky_color = sky;
    d.fog_color = fog;
    d.light_brightness = light;
    d.respawn_here = respawn ? 1 : 0;
    d.java = handle;
    if (!mods_queue_dimension(&d, &err)) { log_warn("forge: dimension %d (%s:%s) not registered: %s", id, d.mod, d.name, err); return -1; }
    return d.id;
}

static void JNICALL n_add_tab(JNIEnv *env, jclass c, jstring mod, jstring id, jstring label, jstring icon) {
    char m[64], i[64], l[128], ic[160];
    const char *err = NULL;
    (void)c;
    jcopy(env, mod, m, sizeof m);
    jcopy(env, id, i, sizeof i);
    jcopy(env, label, l, sizeof l);
    jcopy(env, icon, ic, sizeof ic);
    if (!mods_creative_tab_declare(m, i, l, ic, &err) && err) log_warn("forge: creative tab %s: %s", i, err);
}

static void JNICALL n_add_source(JNIEnv *env, jclass c, jstring modid, jstring name, jstring jar) {
    char m[64], n[128], j[1024];
    (void)c;
    mods_add_forge_source(jcopy(env, modid, m, sizeof m), jcopy(env, name, n, sizeof n), jcopy(env, jar, j, sizeof j));
}

static void JNICALL n_flush(JNIEnv *env, jclass c) { (void)env; (void)c; mods_flush_late(); }

static jint JNICALL n_block_id(JNIEnv *env, jclass c, jstring name) {
    char n[160];
    const Block *b;
    (void)c;
    b = block_by_name(jcopy(env, name, n, sizeof n));
    return b ? b->id : -1;
}

static jint JNICALL n_item_id(JNIEnv *env, jclass c, jstring name) {
    char n[160];
    const Item *it;
    (void)c;
    it = item_by_name(jcopy(env, name, n, sizeof n));
    return it ? it->id : -1;
}

/* ------------------------------------------------------------------ natives: the world */

/* A block state crosses as its legacy id, id << 4 | meta: the number vanilla's Block.getStateId gives it, and the
 * one the engine keeps a table for. -1 for a position whose chunk is not loaded. */
static jint JNICALL n_get_state(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint y, jint z) {
    mods_gen_yield_point();      /* a mod's populator reads and writes blocks all the time: mods.c, A MOD'S WORLDGEN */
    World *w = world_of(dim, remote);
    int id = 0, meta;
    (void)env; (void)c;
    /* y = -1 asks whether the chunk is loaded at all (World.isBlockLoaded): 0 yes, -1 no */
    if (y == -1) return w && world_is_chunk_loaded(w, x >> 4, z >> 4) ? 0 : -1;
    if (!w || y < 0 || y > 255) return 0;
    /* WorldServer.getBlockState goes through getChunk -> ChunkProviderServer.provideChunk, which loads the chunk or
     * generates (and populates) it: a mod's populator reading past the chunks around it - a tree whose leaves reach
     * over the edge - sees the real terrain there, as under Forge, rather than air. The client's world answers air. */
    if (!remote && (!g_server.thread || net_thread_is_current(g_server.thread)) && !world_chunk_generating(w, x >> 4, z >> 4))
        world_get_chunk(w, x >> 4, z >> 4);
    meta = block_state_to_legacy(world_get_state(w, x, y, z), &id);
    return (id << 4) | (meta & 15);
}

static jboolean JNICALL n_set_state(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint y, jint z,
                                    jint legacy, jint flags) {
    mods_gen_yield_point();
    World *w = world_of(dim, remote);
    (void)env; (void)c;
    if (!w || y < 0 || y > 255) return JNI_FALSE;
    return world_set_state(w, x, y, z, block_state_from_legacy(legacy >> 4, legacy & 15), flags) ? JNI_TRUE : JNI_FALSE;
}

static jboolean JNICALL n_raining_at(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint y, jint z) {
    World *w = world_of(dim, remote);
    (void)env; (void)c;
    return w && world_is_raining_at(w, x, y, z) ? JNI_TRUE : JNI_FALSE;
}

/* [seed, world time, total time, raining, thundering, loaded] */
static jlongArray JNICALL n_world_info(JNIEnv *env, jclass c, jint dim, jboolean remote) {
    mods_gen_yield_point();
    World *w = world_of(dim, remote);
    /* {seed, time, total time, raining, thundering, valid, spawn x, y, z, game type, hardcore, rain time, thunder time,
     *  rain strength * 1000, thunder strength * 1000, terrain type (0 default 1 flat 2 largeBiomes 3 amplified
     *  4 customized 5 debug)} */
    jlong v[16] = {0};
    jlongArray a;
    (void)c;
    if (w) {
        const char *g = w->info.generator_name;
        v[0] = (jlong)w->info.seed;
        v[1] = (jlong)w->info.world_time;
        v[2] = (jlong)w->info.total_time;
        v[3] = w->info.raining;
        v[4] = w->info.thundering;
        v[5] = 1;
        v[6] = w->info.spawn_x; v[7] = w->info.spawn_y; v[8] = w->info.spawn_z;
        v[9] = w->info.game_type; v[10] = w->info.hardcore;
        v[11] = w->info.rain_time; v[12] = w->info.thunder_time;
        v[13] = (jlong)(w->rain_strength * 1000.0f); v[14] = (jlong)(w->thunder_strength * 1000.0f);
        v[15] = !strcmp(g, "flat") ? 1 : !strcmp(g, "largeBiomes") || !strcmp(g, "largebiomes") ? 2
              : !strcmp(g, "amplified") ? 3 : !strcmp(g, "customized") ? 4 : !strncmp(g, "debug", 5) ? 5 : 0;
    }
    a = (*env)->NewLongArray(env, 16);
    if (a) (*env)->SetLongArrayRegion(env, a, 0, 16, v);
    return a;
}

/* World.getWorldBorder: that world's border as the engine has it, {centre x, centre z (as getCenterX/Z answer them,
 * the Nether's divided by 8), diameter now, target, time left (ms), world size, damage amount, damage buffer,
 * warning time, warning distance, valid}. Read without wb_diameter, whose finishing a resize tells the server's
 * listener: this may be asked from any thread the mod runs on. */
static jdoubleArray JNICALL n_world_border(JNIEnv *env, jclass c, jint dim, jboolean remote) {
    World *w = world_of(dim, remote);
    jdouble v[11] = {0};
    jdoubleArray a;
    (void)c;
    if (w) {
        WorldBorder *b = world_border(w);
        int64_t now = util_wall_millis(), left = 0;
        double d = b->start_diameter;
        if (b->end_diameter != b->start_diameter) {
            double f = (double)((float)(now - b->start_time) / (float)(b->end_time - b->start_time));
            if (f < 1.0) { d = b->start_diameter + (b->end_diameter - b->start_diameter) * f; left = b->end_time - now; }
            else d = b->end_diameter;
        }
        v[0] = wb_center_x(b); v[1] = wb_center_z(b);
        v[2] = d; v[3] = b->end_diameter; v[4] = (jdouble)left; v[5] = b->world_size;
        v[6] = b->damage_amount; v[7] = b->damage_buffer; v[8] = b->warning_time; v[9] = b->warning_distance;
        v[10] = 1;
    }
    a = (*env)->NewDoubleArray(env, 11);
    if (a) (*env)->SetDoubleArrayRegion(env, a, 0, 11, v);
    return a;
}

/* ------------------------------------------------------------------ natives: entities */

/* An entity's state as the Java view needs it, in one call rather than twenty:
 *  [0..2] position, [3..5] motion, [6] yaw, [7] pitch, [8] head yaw, [9] on ground, [10] ticks existed,
 *  [11] dimension, [12] health, [13] sneaking, [14] sprinting, [15] dead, [16] width, [17] height,
 *  [18] fall distance, [19] fire ticks, [20] in water, [21] held item slot (players), [22] exists,
 *  [23..25] last tick position (what a renderer interpolates from), [26..27] a rider's input,
 *  [28] the portal cooldown (Entity.timeUntilPortal), [29..41] what a living thing's renderer animates it by:
 *  render yaw offset and its last, head yaw's last, limb swing, its amount and last, swing progress and its last,
 *  hurt time, death time, max hurt time, last yaw, last pitch, [42] air, [43] in lava, [44] hurt resistant time,
 *  [45] invisible, [46..48] last position, [49] noClip, [50] recently hit, [51] absorption, [52] the stuck arrows'
 *  timer, [53] the attacking player's id (-1). */
#define ENTITY_FIELDS 54
static void entity_fields(Entity *e, jdouble v[ENTITY_FIELDS]) {
    memset(v, 0, sizeof(jdouble) * ENTITY_FIELDS);
    if (e) {
        v[0] = e->posX; v[1] = e->posY; v[2] = e->posZ;
        v[3] = e->motionX; v[4] = e->motionY; v[5] = e->motionZ;
        v[6] = e->rotationYaw; v[7] = e->rotationPitch; v[8] = e->rotationYawHead;
        v[9] = e->onGround; v[10] = e->ticksExisted; v[11] = e->dimension;
        v[12] = e->health; v[13] = e->sneaking; v[14] = e->sprinting; v[15] = e->isDead;
        v[16] = e->width; v[17] = e->height; v[18] = e->fallDistance; v[19] = e->fire;
        v[20] = e->inWater;
        v[21] = e->kind == ENT_PLAYER && e->player ? e->player->current_item : 0;
        v[22] = 1;
        v[23] = e->lastTickPosX; v[24] = e->lastTickPosY; v[25] = e->lastTickPosZ;
        v[26] = e->moveStrafing; v[27] = e->moveForward;   /* a rider's input (CPacketInput), which a vehicle reads */
        v[28] = e->kind == ENT_PLAYER && e->player ? e->player->portal.time_until_portal : e->portal_cooldown;
        v[29] = e->renderYawOffset; v[30] = e->prevRenderYawOffset; v[31] = e->prevRotationYawHead;
        v[32] = e->limbSwing; v[33] = e->limbSwingAmount; v[34] = e->prevLimbSwingAmount;
        v[35] = e->swingProgress; v[36] = e->prevSwingProgress;
        v[37] = e->hurtTime; v[38] = e->deathTime; v[39] = e->maxHurtTime;
        v[40] = e->prevRotationYaw; v[41] = e->prevRotationPitch;
        v[42] = e->air; v[43] = entity_is_in_lava(e); v[44] = e->hurtResistantTime; v[45] = e->invisible;
        v[46] = e->prevPosX; v[47] = e->prevPosY; v[48] = e->prevPosZ; v[49] = e->noClip;
        v[50] = e->recentlyHit; v[51] = e->lv ? e->lv->absorption_amount : 0;
        v[52] = e->lv ? e->lv->arrow_hit_timer : 0;
        v[53] = e->lv && e->lv->attacking_player && !e->lv->attacking_player->isDead ? e->lv->attacking_player->id : -1;
    }
}

static jdoubleArray JNICALL n_entity(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    jdouble v[ENTITY_FIELDS];
    jdoubleArray a;
    (void)c;
    entity_fields(entity_of(dim, remote, id), v);
    a = (*env)->NewDoubleArray(env, ENTITY_FIELDS);
    if (a) (*env)->SetDoubleArrayRegion(env, a, 0, ENTITY_FIELDS, v);
    return a;
}

/* The same, into an array the view keeps (Entity.sc_pull: a pull is the commonest crossing there is, four for every
 * tick of every sim, and the array it came back in was garbage straight away), and for a player its abilities after
 * it, which Peers.player read with a second crossing every time a view was handed out: [54] 1 for a player, then
 * Engine.abilities' eleven values as it gives them (floats). */
#define ENTITY_FIELDS_X (ENTITY_FIELDS + 12)
static void JNICALL n_entity_into(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jdoubleArray out) {
    jdouble v[ENTITY_FIELDS_X];
    Entity *e = entity_of(dim, remote, id);
    Player *p = e && e->kind == ENT_PLAYER ? e->player : NULL;
    jsize n;
    (void)c;
    if (!out) return;
    n = (*env)->GetArrayLength(env, out);
    entity_fields(e, v);
    memset(v + ENTITY_FIELDS, 0, sizeof(jdouble) * (ENTITY_FIELDS_X - ENTITY_FIELDS));
    if (p) {
        jdouble *a = v + ENTITY_FIELDS + 1;
        v[ENTITY_FIELDS] = 1;
        a[0] = (jfloat)p->is_creative; a[1] = (jfloat)p->is_flying; a[2] = (jfloat)p->allow_flying;
        a[3] = (jfloat)p->disable_damage; a[4] = (jfloat)p->allow_edit; a[5] = (jfloat)p->fly_speed; a[6] = (jfloat)p->walk_speed;
        a[7] = (jfloat)p->xp_level; a[8] = (jfloat)p->xp; a[9] = (jfloat)p->xp_total; a[10] = (jfloat)p->game_type;
    }
    (*env)->SetDoubleArrayRegion(env, out, 0, n < ENTITY_FIELDS_X ? n : ENTITY_FIELDS_X, v);
}

static void JNICALL n_entity_move(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jdouble x, jdouble y,
                                  jdouble z, jdouble mx, jdouble my, jdouble mz) {
    Entity *e = entity_of(dim, remote, id);
    (void)env; (void)c;
    if (!e) return;
    if (e->posX != x || e->posY != y || e->posZ != z) entity_set_position(e, x, y, z);
    e->motionX = mx; e->motionY = my; e->motionZ = mz;
}

/* ------------------------------------------------------------------ entities a mod's code makes (World.spawnEntity)
 * and the ones of the mod's own kind (ETF_JAVA), whose Java moves them */

/* World.spawnEntity of a mod entity: an engine entity of the class's type, where the Java object is; its id (the
 * Java object becomes its view: Peers.adopt) */
static jint JNICALL n_spawn_mod(JNIEnv *env, jclass c, jint dim, jint handle, jstring vanilla, jdouble x, jdouble y,
                                jdouble z, jfloat yaw, jfloat pitch, jdouble mx, jdouble my, jdouble mz) {
    World *w = world_of(dim, 0);
    const EntityType *t = NULL;
    char name[96];
    (void)c;
    if (!w) return -1;
    if (handle > 0) {
        const ModEntityDef *d = mods_entity_def_by_java(handle);
        if (d && d->legacy_id >= 0) t = entity_type_by_legacy_id(d->legacy_id);
    } else if (vanilla) {
        t = entity_type_by_name(jcopy(env, vanilla, name, sizeof name));
    }
    if (!t || (t->flags & ETF_UNKNOWN)) return -1;
    Entity *e = entity_create(w, t);
    if (!e) return -1;
    entity_set_position(e, x, y, z);
    e->prevPosX = e->lastTickPosX = x; e->prevPosY = e->lastTickPosY = y; e->prevPosZ = e->lastTickPosZ = z;
    e->rotationYaw = e->prevRotationYaw = yaw;
    e->rotationPitch = e->prevRotationPitch = pitch;
    e->motionX = mx; e->motionY = my; e->motionZ = mz;
    if (!world_add_entity(w, e)) return -1;
    return e->id;
}

/* Entity.move: the engine's collision (MoverType SELF 0, PLAYER 1, PISTON 2, SHULKER 3, SHULKER_BOX 4);
 * {x, y, z, motion x, y, z, onGround, collidedHorizontally, collidedVertically, fallDistance, isInWeb,
 *  distanceWalkedModified} */
static jdoubleArray JNICALL n_move(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint type, jdouble dx,
                                   jdouble dy, jdouble dz) {
    Entity *e = entity_of(dim, remote, id);
    jdouble v[12];
    (void)c;
    if (!e) return NULL;
    entity_move(e, type, dx, dy, dz);
    v[0] = e->posX; v[1] = e->posY; v[2] = e->posZ;
    v[3] = e->motionX; v[4] = e->motionY; v[5] = e->motionZ;
    v[6] = e->onGround; v[7] = e->collidedHorizontally; v[8] = e->collidedVertically;
    v[9] = e->fallDistance; v[10] = e->isInWeb; v[11] = e->distanceWalkedModified;
    jdoubleArray a = (*env)->NewDoubleArray(env, 12);
    if (a) (*env)->SetDoubleArrayRegion(env, a, 0, 12, v);
    return a;
}

/* what a view changed besides position and motion: rotation, size, noClip */
static void JNICALL n_pose(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jfloat yaw, jfloat pitch,
                           jfloat w, jfloat h, jboolean noclip) {
    Entity *e = entity_of(dim, remote, id);
    (void)env; (void)c;
    if (!e) return;
    e->rotationYaw = yaw;
    e->rotationPitch = pitch;
    if (w > 0.0f && h > 0.0f && (w != e->width || h != e->height)) entity_set_size(e, w, h);
    e->noClip = noclip ? 1 : 0;
}

/* Entity.timeUntilPortal set by a mod (Twilight Forest's portal, which sends an entity only when it is 0) */
static void JNICALL n_portal_cooldown(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint ticks) {
    Entity *e = entity_of(dim, remote, id);
    (void)env; (void)c;
    if (e && e->kind == ENT_PLAYER && e->player) e->player->portal.time_until_portal = ticks;
    else if (e) e->portal_cooldown = ticks;
}

/* the compound an entity was loaded from (its Java's readEntityFromNBT reads its own fields from it); empty: none */
static jbyteArray JNICALL n_raw_nbt(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    Entity *e = entity_of(dim, remote, id);
    size_t len = 0;
    uint8_t *data;
    jbyteArray a;
    (void)c;
    if (!e || !e->raw_nbt) return (*env)->NewByteArray(env, 0);
    data = nbt_serialize(e->raw_nbt, &len);
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

static void JNICALL n_entity_overrides(JNIEnv *env, jclass c, jstring mod, jstring name, jint mask) {
    char m[64], n[64];
    (void)c;
    mods_entity_set_overrides(jcopy(env, mod, m, sizeof m), jcopy(env, name, n, sizeof n), mask);
}

static void JNICALL n_entity_flags(JNIEnv *env, jclass c, jstring mod, jstring name, jboolean collidable,
                                   jboolean pushable, jboolean solid) {
    char m[64], n[64];
    (void)c;
    mods_entity_set_flags(jcopy(env, mod, m, sizeof m), jcopy(env, name, n, sizeof n), collidable ? 1 : 0, pushable ? 1 : 0,
                          solid ? 1 : 0);
}

/* Entity.startRiding (vehicle >= 0) / dismountRidingEntity (vehicle < 0); 1 when riding */
static jboolean JNICALL n_ride(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint vehicle, jboolean force) {
    Entity *e = entity_of(dim, remote, id);
    (void)env; (void)c;
    if (!e) return JNI_FALSE;
    if (vehicle < 0) { if (e->riding) entity_dismount(e); return JNI_FALSE; }
    Entity *v = entity_of(dim, remote, vehicle);
    if (!v || v == e) return JNI_FALSE;
    return entity_start_riding(e, v, force ? 1 : 0) ? JNI_TRUE : JNI_FALSE;
}

/* {the entity it rides (-1), then its passengers' ids} */
static jintArray JNICALL n_riding(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    Entity *e = entity_of(dim, remote, id);
    int count = e && e->passenger_count > 0 ? e->passenger_count : 0;
    jint *v = xmalloc(sizeof *v * (size_t)(count + 1));   /* getPassengers has no limit, nor has this */
    int n = 1;
    (void)c;
    v[0] = e && e->riding ? e->riding->id : -1;
    for (int i = 0; i < count; i++) if (e->passengers[i]) v[n++] = e->passengers[i]->id;
    jintArray a = (*env)->NewIntArray(env, n);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, n, v);
    free(v);
    return a;
}

/* NativeBridge.ridingEpoch: entity.h's count of riding changes, which the Java side reads where it lies */
static jobject JNICALL n_riding_epoch(JNIEnv *env, jclass c) {
    (void)c;
    return (*env)->NewDirectByteBuffer(env, (void *)&g_entity_riding_epoch, (jlong)sizeof g_entity_riding_epoch);
}

/* EntityRegistry.registerModEntity's tracking numbers for one of the mod's types */
/* a Forge mob whose own Render draws it (a RenderLiving / RenderBiped with the mod's model) */
static void JNICALL n_entity_java_render(JNIEnv *env, jclass c, jstring mod, jstring name) {
    char m[64], n[64];
    (void)c;
    mods_entity_set_java_render(jcopy(env, mod, m, sizeof m), jcopy(env, name, n, sizeof n), 1);
}

static void JNICALL n_entity_tracking(JNIEnv *env, jclass c, jstring mod, jstring name, jint range, jint freq,
                                      jboolean velocity) {
    char m[64], n[64];
    (void)c;
    mods_entity_set_tracking(jcopy(env, mod, m, sizeof m), jcopy(env, name, n, sizeof n), range, freq, velocity ? 1 : 0);
}

/* DamageSource.damageType -> the engine's DMG_* id */
static int damage_id(const char *t) {
    static const struct { const char *name; int id; } T[] = {
        {"generic", DMG_GENERIC}, {"inFire", DMG_IN_FIRE}, {"onFire", DMG_ON_FIRE}, {"lava", DMG_LAVA},
        {"fall", DMG_FALL}, {"outOfWorld", DMG_OUT_OF_WORLD}, {"starve", DMG_STARVE}, {"hotFloor", DMG_HOT_FLOOR},
        {"inWall", DMG_IN_WALL}, {"cramming", DMG_CRAMMING}, {"drown", DMG_DROWN}, {"cactus", DMG_CACTUS},
        {"flyIntoWall", DMG_FLY_INTO_WALL}, {"explosion", DMG_EXPLOSION}, {"magic", DMG_MAGIC},
        {"wither", DMG_WITHER}, {"anvil", DMG_ANVIL}, {"fallingBlock", DMG_FALLING_BLOCK},
        {"lightningBolt", DMG_LIGHTNING}, {"mob", DMG_MOB}, {"player", DMG_PLAYER}, {"arrow", DMG_ARROW},
        {"thrown", DMG_THROWN}, {"fireball", DMG_FIREBALL}, {"indirectMagic", DMG_INDIRECT_MAGIC},
        {"thorns", DMG_THORNS}, {"dragonBreath", DMG_DRAGON_BREATH}, {"fireworks", DMG_FIREWORKS},
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (!strcmp(T[i].name, t)) return T[i].id;
    return DMG_GENERIC;
}

static jboolean JNICALL n_entity_attack(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring type,
                                        jfloat amount) {
    Entity *e = entity_of(dim, remote, id);
    char t[64];
    (void)c;
    if (!e) return JNI_FALSE;
    return entity_attack(e, damage_id(jcopy(env, type, t, sizeof t)), amount) ? JNI_TRUE : JNI_FALSE;
}

static void JNICALL n_entity_kill(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    Entity *e = entity_of(dim, remote, id);
    (void)env; (void)c;
    if (e) entity_set_dead(e);
}

/* Entity.changeDimension: a player is the server's EntityPlayerMP.changeDimension (same id); anything else with
 * vanilla's Teleporter is the server's Entity.changeDimension (sv_entity_change_dimension_to: the travel event, the
 * 8:1 scaled and border-clamped position, Teleporter.placeInExistingPortal - Forge's Teleporter.placeEntity, which
 * builds nothing for a non-player - the End's spawn coordinate, the copy spawned and the old one dead). portal false
 * for a mod's own ITeleporter or a mod's own transfer (IndustrialCraft's teleporter), which places it itself: a copy
 * read from its saved compound, in the new world at the same place. The id the entity has now; -1 when it did not
 * move. */
static jint JNICALL n_change_dimension(JNIEnv *env, jclass c, jint dim, jint id, jint to, jboolean portal) {
    Entity *e = entity_of(dim, 0, id);
    ServerPlayer *sp;
    (void)env; (void)c;
    if (!e) return -1;
    if (e->kind == ENT_PLAYER) {
        sp = sv_player_of(e);
        if (!sp) return -1;
        sv_change_dimension_ex(sp, to, portal ? 1 : 0);
        return e->world && e->world->dimension == to ? e->id : -1;
    }
    if (portal) {
        Entity *n = NULL;
        if (e->world && e->world->dimension == to) return -1;
        e->isDead = 0;                      /* World.removeEntity came first (a mod's own transfer) */
        if (!sv_entity_change_dimension_to(e, to, &n) || !n) return -1;
        return n->id;
    }
    World *tw = world_of(to, 0);
    if (!tw || tw == e->world || e->riding || e->passenger_count > 0) return -1;
    e->isDead = 0;                          /* World.removeEntity came first (a mod's own transfer) */
    Nbt *tag = entity_to_nbt(e, NULL);
    if (!tag) return -1;
    world_request_chunks(tw, floor_i(e->posX) >> 4, floor_i(e->posZ) >> 4, 0, 1);
    Entity *n = entity_create_from_nbt(tw, tag, 0);
    nbt_free(tag);
    if (!n) return -1;
    world_add_entity(tw, n);
    entity_set_dead(e);
    return n->id;
}

/* setLocationAndAngles / setPositionAndUpdate / NetHandlerPlayServer.setPlayerLocation on the server: a player is
 * moved with the position packet its client must answer, anything else simply moved */
static void JNICALL n_teleport(JNIEnv *env, jclass c, jint dim, jint id, jdouble x, jdouble y, jdouble z, jfloat yaw,
                               jfloat pitch) {
    Entity *e = entity_of(dim, 0, id);
    ServerPlayer *sp;
    (void)env; (void)c;
    if (!e) return;
    sp = e->kind == ENT_PLAYER ? sv_player_of(e) : NULL;
    if (sp) sv_set_player_location(sp, x, y, z, yaw, pitch, 0);
    else entity_set_location_and_angles(e, x, y, z, yaw, pitch);
}

/* Teleporter.placeInPortal: vanilla's portal search and portal building (dimension.c) */
static void JNICALL n_place_in_portal(JNIEnv *env, jclass c, jint dim, jint id, jfloat yaw) {
    Entity *e = entity_of(dim, 0, id);
    ServerPlayer *sp;
    (void)env; (void)c;
    if (!e || !e->world) return;
    dimension_place_in_portal(e->world, e, yaw);
    sp = e->kind == ENT_PLAYER ? sv_player_of(e) : NULL;
    if (sp) sv_set_player_location(sp, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch, 0);
}

/* Teleporter.placeInExistingPortal alone: the search (and destination cache) of the entity's world; false when no
 * portal is near, and then the entity has not moved */
static jboolean JNICALL n_place_in_existing_portal(JNIEnv *env, jclass c, jint dim, jint id, jfloat yaw) {
    Entity *e = entity_of(dim, 0, id);
    ServerPlayer *sp;
    (void)env; (void)c;
    if (!e || !e->world) return JNI_FALSE;
    if (!dimension_place_in_existing_portal(e->world, e, yaw)) return JNI_FALSE;
    sp = e->kind == ENT_PLAYER ? sv_player_of(e) : NULL;
    if (sp) sv_set_player_location(sp, e->posX, e->posY, e->posZ, e->rotationYaw, e->rotationPitch, 0);
    return JNI_TRUE;
}

/* Teleporter.makePortal alone: a portal built near the entity, which is not moved; true as vanilla's */
static jboolean JNICALL n_make_portal(JNIEnv *env, jclass c, jint dim, jint id) {
    Entity *e = entity_of(dim, 0, id);
    (void)env; (void)c;
    if (!e || !e->world) return JNI_FALSE;
    return dimension_make_portal(e->world, e) ? JNI_TRUE : JNI_FALSE;
}

/* The stack in a player's hand: [item id, count, damage], item id 0 for an empty hand. */
static jintArray JNICALL n_held(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint hand) {
    Entity *e = entity_of(dim, remote, id);
    jint v[3] = {0, 0, 0};
    jintArray a;
    (void)c;
    if (e && e->kind == ENT_PLAYER && e->player) {
        const ItemStack *s = hand == 1 ? &e->player->offhand : &e->player->main[e->player->current_item];
        if (s->count > 0) { v[0] = s->id; v[1] = s->count; v[2] = s->damage; }
    }
    a = (*env)->NewIntArray(env, 3);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 3, v);
    return a;
}

/* ------------------------------------------------------------------ natives: text */

static jstring JNICALL n_translate(JNIEnv *env, jclass c, jstring key) {
    char k[256];
    (void)c;
    return fj_str(env, i18n(jcopy(env, key, k, sizeof k)));
}

static jboolean JNICALL n_has_translation(JNIEnv *env, jclass c, jstring key) {
    char k[256];
    (void)c;
    return i18n_has(jcopy(env, key, k, sizeof k)) ? JNI_TRUE : JNI_FALSE;
}

/* ------------------------------------------------------------------ stacks as NBT
 * A stack crosses as ItemStack.writeToNBT writes it, in a root compound: registry names rather than numbers (a mod
 * item has a different number on each side), and the whole tag. An empty stack is a zero-length array. */
static jbyteArray stack_bytes(JNIEnv *env, const ItemStack *s) {
    jbyteArray a;
    if (!s || stack_empty(s)) return (*env)->NewByteArray(env, 0);
    Nbt *c = stack_to_nbt(s, "");
    size_t len = 0;
    uint8_t *data = nbt_serialize(c, &len);
    nbt_free(c);
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

static ItemStack stack_of_bytes(JNIEnv *env, jbyteArray a) {
    ItemStack st = stack_make(0, 0, 0);
    jsize n = a ? (*env)->GetArrayLength(env, a) : 0;
    if (n <= 0) return st;
    uint8_t *data = xmalloc((size_t)n);
    (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)data);
    Nbt *c = nbt_parse(data, (size_t)n);
    free(data);
    if (c) { st = stack_from_nbt(c); nbt_free(c); }
    return st;
}

/* FillBucketEvent (item.h g_forge_bucket_hook): Bridge.fillBucket -> null, {1} or {2, the filled bucket's NBT...} */
static jmethodID m_fill_bucket;
static int fill_bucket(World *w, Entity *player, int hand, const ItemStack *held, int hit_type, int x, int y, int z,
                       int face, double hx, double hy, double hz, ItemStack *filled) {
    JNIEnv *env = fj_get_env();
    int r = 0;
    if (!env || !g_bridge || !m_fill_bucket || !w || !player) return 0;
    mods_lock();
    jbyteArray st = stack_bytes(env, held);
    jbyteArray a = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_bridge, m_fill_bucket, w->dimension,
                                                             w->is_remote ? JNI_TRUE : JNI_FALSE, player->id, hand, st, hit_type,
                                                             x, y, z, face, hx, hy, hz);
    if (!fj_check(env, "Bridge.fillBucket") && a) {
        jsize n = (*env)->GetArrayLength(env, a);
        jbyte code = 0;
        if (n > 0) (*env)->GetByteArrayRegion(env, a, 0, 1, &code);
        if (code == 1) r = 1;
        else if (code == 2 && n > 1) {
            uint8_t *data = xmalloc((size_t)n - 1);
            (*env)->GetByteArrayRegion(env, a, 1, n - 1, (jbyte *)data);
            Nbt *c = nbt_parse(data, (size_t)n - 1);
            free(data);
            if (c) { *filled = stack_from_nbt(c); nbt_free(c); r = 2; }
        }
    }
    if (a) (*env)->DeleteLocalRef(env, a);
    if (st) (*env)->DeleteLocalRef(env, st);
    mods_unlock();
    return r;
}

/* BonemealEvent (mods.h g_forge_bonemeal_hook): Bridge.bonemeal -> 0 / 1 / -1 */
static jmethodID m_bonemeal;
static int bonemeal_event(World *w, Entity *player, int x, int y, int z, int hand) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_bridge || !m_bonemeal || !w) return 0;
    mods_lock();
    jint r = (*env)->CallStaticIntMethod(env, g_bridge, m_bonemeal, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE,
                                         player ? player->id : -1, x, y, z, hand);
    if (fj_check(env, "Bridge.bonemeal")) r = 0;
    mods_unlock();
    return r;
}

/* InventoryPlayer's slot numbers: 0-35 main, 36-39 armour (feet first), 40 the off hand */
static ItemStack *inventory_slot(Entity *e, int slot) {
    Player *p = e && e->kind == ENT_PLAYER ? e->player : NULL;
    if (!p || slot < 0 || slot > 40) return NULL;
    return slot < 36 ? &p->main[slot] : slot < 40 ? &p->armor[slot - 36] : &p->offhand;
}

static jbyteArray JNICALL n_inv_get(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint slot) {
    (void)c;
    return stack_bytes(env, inventory_slot(entity_of(dim, remote, id), slot));
}

static void JNICALL n_inv_set(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint slot, jbyteArray a) {
    ItemStack *dst = inventory_slot(entity_of(dim, remote, id), slot);
    (void)c;
    if (!dst) return;
    stack_free(dst);
    *dst = stack_of_bytes(env, a);
}

/* A living entity's equipment (EntityLivingBase.getItemStackFromSlot / setItemStackToSlot): slot 0 main hand, 1 off
 * hand, 2 feet, 3 legs, 4 chest, 5 head - a mob's own or a player's; set only on the server, whose tracker tells the
 * clients. */
static jbyteArray JNICALL n_equipment(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint slot) {
    (void)c;
    return stack_bytes(env, entity_equipment(entity_of(dim, remote, id), slot));
}

static void JNICALL n_set_equipment(JNIEnv *env, jclass c, jint dim, jint id, jint slot, jbyteArray a) {
    Entity *e = entity_of(dim, 0, id);
    (void)c;
    if (!e || e->player || slot < 0 || slot > 5) return;
    entity_set_equipment(e, slot, stack_of_bytes(env, a));
}

/* ------------------------------------------------------------------ natives: screens (slopcraft.forge.Guis) */

static jint JNICALL n_open_window(JNIEnv *env, jclass c, jint dim, jint player, jint handle, jstring mod, jint gui,
                                  jint x, jint y, jint z, jintArray layout) {
    Entity *e = entity_of(dim, 0, player);
    ServerPlayer *sp = e ? sv_player_of(e) : NULL;
    char m[128];
    jint buf[MAX_SLOTS];
    jsize n = layout ? (*env)->GetArrayLength(env, layout) : 0;
    int lay[MAX_SLOTS];
    (void)c;
    if (!sp || n > MAX_SLOTS) return -1;    /* (no slots at all is a Container like any other to FML's openGui) */
    if (n > 0) (*env)->GetIntArrayRegion(env, layout, 0, n, buf);
    for (jsize i = 0; i < n; i++) lay[i] = buf[i];
    return sv_window_open_forge(sp, handle, jcopy(env, mod, m, sizeof m), gui, x, y, z, lay, (int)n);
}

/* Minecraft.displayGuiScreen: a plain screen, or a GuiContainer whose Container is window window (slots as
 * Guis.describe gives them: code, x, y per slot) */
static void JNICALL n_show_screen(JNIEnv *env, jclass c, jint handle, jboolean container, jint window, jint xs, jint ys,
                                  jintArray slots) {
    Screen *s = NULL;
    (void)c;
    if (!forge_on_client_thread()) { log_warn("forge: a screen was opened off the client thread; ignored"); return; }
    if (container && window > 0 && slots) {
        jsize n = (*env)->GetArrayLength(env, slots);
        jint *v = (*env)->GetIntArrayElements(env, slots, NULL);
        if (v) {
            int *lay = xmalloc(sizeof(int) * (size_t)(n + 1));
            for (jsize i = 0; i < n; i++) lay[i] = v[i];
            (*env)->ReleaseIntArrayElements(env, slots, v, JNI_ABORT);
            net_adopt_window(window, "forge:");
            s = net_gui_forge_container(&g_game, window, handle, xs, ys, lay, (int)(n / 3));
            free(lay);
        }
    } else {
        if (container) log_warn("forge: a GuiContainer shown without a window has no slots to show");
        s = net_gui_forge_screen(&g_game, handle);
    }
    if (s) {
        int geom[4];
        g_forge_screen_event_posted = 1;      /* Minecraft.displayGuiScreen posted GuiOpenEvent already */
        /* a screen of the mod's own over the engine's container screen leaves that open behind it, as vanilla's
         * displayGuiScreen does (JEI's recipes over a chest go back to it); one with a window of its own replaces it */
        if (container) game_display_screen(&g_game, s);
        else game_display_screen_over(&g_game, s, g_game.screen && net_gui_vanilla_container(g_game.screen, geom));
        g_forge_screen_event_posted = 0;
    }
}

/* EntityPlayerMP.getNextWindowId / Container.addListener / closeScreen / sendWindowProperty (Guis) */
static jint JNICALL n_next_window_id(JNIEnv *env, jclass c, jint dim, jint player) {
    Entity *e = entity_of(dim, 0, player);
    (void)env; (void)c;
    return sv_window_next_id(e ? sv_player_of(e) : NULL);
}

static jint JNICALL n_attach_window(JNIEnv *env, jclass c, jint dim, jint player, jint handle, jint window, jintArray layout) {
    Entity *e = entity_of(dim, 0, player);
    ServerPlayer *sp = e ? sv_player_of(e) : NULL;
    jint buf[MAX_SLOTS];
    int lay[MAX_SLOTS];
    jsize n = layout ? (*env)->GetArrayLength(env, layout) : 0;
    (void)c;
    if (!sp || n <= 0 || n > MAX_SLOTS) return -1;
    (*env)->GetIntArrayRegion(env, layout, 0, n, buf);
    for (jsize i = 0; i < n; i++) lay[i] = buf[i];
    return sv_window_attach_forge(sp, handle, window, lay, (int)n);
}

static void JNICALL n_close_window(JNIEnv *env, jclass c, jint dim, jint player, jboolean send) {
    Entity *e = entity_of(dim, 0, player);
    (void)env; (void)c;
    if (e) sv_window_close(sv_player_of(e), send ? 1 : 0);
}

static void JNICALL n_window_property(JNIEnv *env, jclass c, jint dim, jint player, jint window, jint prop, jint value) {
    Entity *e = entity_of(dim, 0, player);
    (void)env; (void)c;
    if (e) sv_window_property(sv_player_of(e), window, prop, value);
}

static void JNICALL n_close_screen(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    if (forge_on_client_thread()) {
        g_forge_screen_event_posted = 1;
        game_display_screen(&g_game, NULL);
        g_forge_screen_event_posted = 0;
    }
}

/* IResourceManager.getResource: the engine's whole resource stack, a mod's assets included */
static jbyteArray JNICALL n_asset_read(JNIEnv *env, jclass c, jstring ns, jstring path) {
    char n[128], p[1024];
    size_t len = 0;
    uint8_t *data;
    jbyteArray a;
    (void)c;
    data = assets_load(jcopy(env, ns, n, sizeof n), jcopy(env, path, p, sizeof p), &len);
    if (!data) return NULL;
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

static jint JNICALL n_font_width(JNIEnv *env, jclass c, jstring s) {
    const char *u;
    jint w;
    (void)c;
    if (!s) return 0;
    u = (*env)->GetStringUTFChars(env, s, NULL);
    w = u ? font_width(u) : 0;
    if (u) (*env)->ReleaseStringUTFChars(env, s, u);
    return w;
}

static jboolean JNICALL n_key_down(JNIEnv *env, jclass c, jint key) { (void)env; (void)c; return plat_key_down(key) ? JNI_TRUE : JNI_FALSE; }

static void JNICALL n_ui_sound(JNIEnv *env, jclass c, jstring name) {
    char n[128];
    (void)c;
    if (forge_on_client_thread()) sound_play_ui(jcopy(env, name, n, sizeof n), 1.0f);
}

static jboolean JNICALL n_on_client_thread(JNIEnv *env, jclass c) { (void)env; (void)c; return forge_on_client_thread() ? JNI_TRUE : JNI_FALSE; }
/* MinecraftServer.isCallingFromMinecraftThread: the server's thread, or the game's while the server has none (Lua
 * mods keep it there: server_net.c server_thread_start) - the server's code runs there then, and a mod that checks
 * before touching its world must not be told otherwise */
static jboolean JNICALL n_on_server_thread(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    return !g_server.thread || net_thread_is_current(g_server.thread) ? JNI_TRUE : JNI_FALSE;
}

/* ------------------------------------------------------------------ the table */

#define NM(n, s, f) {(char *)(n), (char *)(s), (void *)(uintptr_t)(void (*)(void))(f)}
/* mods.c g_mods_gen_yield_ok_hook (A MOD'S WORLDGEN, LET INTO): may the calling thread's Java stop where it is,
 * inside a native, while the client's thread runs Java? The danger is a lock the stopped thread holds that the client's
 * code then asks for: the client would wait for this thread, which waits for the bus lock the client holds. The layer's
 * own locks are the monitors of its classes (Peers, Tiles, Net, ...), taken by the client's calls all the time; a
 * class's static initialiser is the same kind of lock; and the class loaders hold theirs while they load. So the Java
 * stack is read (JVMTI, which the layer asks for nothing else) and the answer is no when any frame is in a static
 * initialiser, in a class loader, or in one of the layer's classes other than the path a worldgen call reaches a
 * block by (Worldgen and its terrain events, Bridge, NativeBridge, Engine, EngineSection: no lock and no shared
 * scratch among them). A mod's own worldgen code is not looked into
 * (JVMTI tells which monitors a thread owns only to an agent loaded with the JVM, not to an environment asked for
 * afterwards): a mod that took a Java lock of its own around a block read in its worldgen, and took the same lock in
 * its client code, would hang here. None of the mods measured does - Twilight Forest and IndustrialCraft have no
 * Java lock at all, Underground Biomes one, around a list of its own with no block read inside - and SC_GEN_YIELD=0
 * turns the yield off. Asked only when a client thread is waiting for the bus lock (a few hundred times a second at
 * most); without JVMTI there is no yield. */
static jvmtiEnv *g_jvmti;

static int frame_may_stop(jmethodID m) {
    char *name = NULL, *sig = NULL;
    jclass k = NULL;
    int ok = 0;
    if ((*g_jvmti)->GetMethodName(g_jvmti, m, &name, NULL, NULL) != JVMTI_ERROR_NONE) return 0;
    if ((*g_jvmti)->GetMethodDeclaringClass(g_jvmti, m, &k) == JVMTI_ERROR_NONE && k &&
        (*g_jvmti)->GetClassSignature(g_jvmti, k, &sig, NULL) == JVMTI_ERROR_NONE && sig) {
        ok = strcmp(name, "<clinit>") != 0 && !strstr(sig, "ClassLoader;");
        if (ok && !strncmp(sig, "Lslopcraft/", 11))
            ok = !strcmp(sig, "Lslopcraft/forge/NativeBridge;") || !strcmp(sig, "Lslopcraft/forge/Bridge;") ||
                 !strcmp(sig, "Lslopcraft/forge/Engine;") || !strcmp(sig, "Lslopcraft/forge/EngineSection;") ||
                 !strcmp(sig, "Lslopcraft/forge/Worldgen;") || !strncmp(sig, "Lslopcraft/forge/Worldgen$", 26) ||
                 !strcmp(sig, "Lslopcraft/forge/TerrainEvents;") || !strncmp(sig, "Lslopcraft/forge/TerrainEvents$", 31);
    }
    if (sig) (*g_jvmti)->Deallocate(g_jvmti, (unsigned char *)sig);
    if (name) (*g_jvmti)->Deallocate(g_jvmti, (unsigned char *)name);
    if (k) {
        JNIEnv *env = fj_get_env();
        if (env) (*env)->DeleteLocalRef(env, k);
    }
    return ok;
}

static int gen_yield_ok(void) {
    jvmtiFrameInfo frames[256];
    jint count = 0;
    if (!g_jvmti) return 0;
    if ((*g_jvmti)->GetStackTrace(g_jvmti, NULL, 0, 256, frames, &count) != JVMTI_ERROR_NONE || count >= 256) return 0;
    for (jint i = 0; i < count; i++) if (!frame_may_stop(frames[i].method)) return 0;
    return 1;
}

static void gen_yield_install(void) {
    const char *off = getenv("SC_GEN_YIELD");
    if (g_jvmti || !fj_vm || (off && !strcmp(off, "0"))) return;
    if ((*fj_vm)->GetEnv(fj_vm, (void **)&g_jvmti, JVMTI_VERSION_1_0) != JNI_OK || !g_jvmti) {
        g_jvmti = NULL;
        log_info("forge: no JVMTI; a mod's worldgen holds the bus lock to its end");
        return;
    }
    g_mods_gen_yield_ok_hook = gen_yield_ok;
}

/* r4: a structure template's compound (Template.writeToNBT) through the save's registry numbering - to the engine's
 * as TemplateManager reads one, back to the world's as it writes one (slopcraft.forge.SCTemplateManager) */
static jbyteArray JNICALL n_regids_template(JNIEnv *env, jclass c, jbyteArray nbt, jboolean to_world) {
    (void)c;
    Nbt *root = nbt ? fj_nbt_from_java(env, nbt) : NULL;
    if (!root) return nbt;
    world_regids_template_translate(world_of(0, 0), root, to_world == JNI_TRUE);
    jbyteArray out = fj_nbt_to_java(env, root);
    nbt_free(root);
    return out;
}

static const JNINativeMethod g_bridge_natives[] = {
    NM("regidsTemplate", "([BZ)[B", n_regids_template),
    NM("addBlock", "(Ljava/lang/String;Ljava/lang/String;IFFILjava/lang/String;Ljava/lang/String;IILjava/lang/String;Ljava/lang/String;II)Z", n_add_block),
    NM("blockExtra", "(ILjava/lang/String;Ljava/lang/String;[II)V", n_block_extra),
    NM("addItem", "(Ljava/lang/String;Ljava/lang/String;ILjava/lang/String;ILjava/lang/String;IZ)Z", n_add_item),
    NM("addEntity", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;FFLjava/lang/String;III)Z", n_add_entity),
    NM("addBiome", "(ILjava/lang/String;Ljava/lang/String;FFIIIZZ)V", n_add_biome),
    NM("addDimension", "(ILjava/lang/String;Ljava/lang/String;ILjava/lang/String;ZZIIFZI)I", n_add_dimension),
    NM("addCreativeTab", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V", n_add_tab),
    NM("creativeSubtypes", "(I[I[[B)V", n_creative_subtypes),
    NM("addSource", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V", n_add_source),
    NM("flush", "()V", n_flush),
    NM("blockId", "(Ljava/lang/String;)I", n_block_id),
    NM("itemId", "(Ljava/lang/String;)I", n_item_id),
    NM("getState", "(IZIII)I", n_get_state),
    NM("setState", "(IZIIIII)Z", n_set_state),
    NM("rainingAt", "(IZIII)Z", n_raining_at),
    NM("worldInfo", "(IZ)[J", n_world_info),
    NM("worldBorder", "(IZ)[D", n_world_border),
    NM("entity", "(IZI)[D", n_entity),
    NM("entityInto", "(IZI[D)V", n_entity_into),
    NM("entityMove", "(IZIDDDDDD)V", n_entity_move),
    NM("spawnMod", "(IILjava/lang/String;DDDFFDDD)I", n_spawn_mod),
    NM("move", "(IZIIDDD)[D", n_move),
    NM("pose", "(IZIFFFFZ)V", n_pose),
    NM("portalCooldown", "(IZII)V", n_portal_cooldown),
    NM("rawNbt", "(IZI)[B", n_raw_nbt),
    NM("entityTracking", "(Ljava/lang/String;Ljava/lang/String;IIZ)V", n_entity_tracking),
    NM("entityJavaRender", "(Ljava/lang/String;Ljava/lang/String;)V", n_entity_java_render),
    NM("ride", "(IZIIZ)Z", n_ride),
    NM("entityFlags", "(Ljava/lang/String;Ljava/lang/String;ZZZ)V", n_entity_flags),
    NM("entityOverrides", "(Ljava/lang/String;Ljava/lang/String;I)V", n_entity_overrides),
    NM("riding", "(IZI)[I", n_riding),
    NM("ridingEpoch", "()Ljava/nio/ByteBuffer;", n_riding_epoch),
    NM("entityAttack", "(IZILjava/lang/String;F)Z", n_entity_attack),
    NM("entityKill", "(IZI)V", n_entity_kill),
    NM("changeDimension", "(IIIZ)I", n_change_dimension),
    NM("teleport", "(IIDDDFF)V", n_teleport),
    NM("placeInPortal", "(IIF)V", n_place_in_portal),
    NM("placeInExistingPortal", "(IIF)Z", n_place_in_existing_portal),
    NM("makePortal", "(II)Z", n_make_portal),
    NM("held", "(IZII)[I", n_held),
    NM("translate", "(Ljava/lang/String;)Ljava/lang/String;", n_translate),
    NM("hasTranslation", "(Ljava/lang/String;)Z", n_has_translation),
    NM("invGet", "(IZII)[B", n_inv_get),
    NM("equipment", "(IZII)[B", n_equipment),
    NM("setEquipment", "(III[B)V", n_set_equipment),
    NM("invSet", "(IZII[B)V", n_inv_set),
    NM("openWindow", "(IIILjava/lang/String;IIII[I)I", n_open_window),
    NM("showScreen", "(IZIII[I)V", n_show_screen),
    NM("nextWindowId", "(II)I", n_next_window_id),
    NM("attachWindow", "(IIII[I)I", n_attach_window),
    NM("closeWindow", "(IIZ)V", n_close_window),
    NM("windowProperty", "(IIIII)V", n_window_property),
    NM("closeScreen", "()V", n_close_screen),
    NM("fontWidth", "(Ljava/lang/String;)I", n_font_width),
    NM("assetRead", "(Ljava/lang/String;Ljava/lang/String;)[B", n_asset_read),
    NM("keyDown", "(I)Z", n_key_down),
    NM("uiSound", "(Ljava/lang/String;)V", n_ui_sound),
    NM("onClientThread", "()Z", n_on_client_thread),
    NM("onServerThread", "()Z", n_on_server_thread),
};

/* ------------------------------------------------------------------ the callbacks the engine makes */

static int item_use(int handle, Entity *player, World *w, int on_block, int x, int y, int z, int hand, int face,
                    float hx, float hy, float hz) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_bridge || !player || !w) return 0;
    r = (*env)->CallStaticIntMethod(env, g_bridge, m_item_use, handle, player->id, w->dimension,
                                    w->is_remote ? JNI_TRUE : JNI_FALSE, on_block ? JNI_TRUE : JNI_FALSE,
                                    x, y, z, hand, face, hx, hy, hz);
    if (fj_check(env, "Bridge.itemUse")) return 0;
    return r;                          /* 1 when the Java item answered EnumActionResult.SUCCESS */
}

static int block_drop(int handle, int what, int meta, int fortune) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_bridge) return what == 1 ? 1 : 0;
    r = (*env)->CallStaticIntMethod(env, g_bridge, m_block_drop, handle, what, meta, fortune);
    if (fj_check(env, "Bridge.blockDrop")) return what == 1 ? 1 : 0;
    return r;
}

/* mods.h g_forge_block_drop_chance_hook / g_forge_block_harvest_hook: Forge's break sequence as the mod's Java */
static int block_meta(uint32_t state) {
    const Block *b = bs_block((BState)state);
    return b->cls->meta_from_state(b, (BState)state);
}

static int block_drop_chance(int handle, World *w, int x, int y, int z, uint32_t state, float chance, int fortune) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_bridge || !m_block_drop_chance || !w || w->is_remote) return 0;
    mods_lock();
    r = (*env)->CallStaticIntMethod(env, g_bridge, m_block_drop_chance, handle, w->dimension, x, y, z, block_meta(state),
                                    chance, fortune);
    if (fj_check(env, "Bridge.blockDropChance")) r = 0;
    mods_unlock();
    return r;
}

static int block_harvest(int handle, World *w, int x, int y, int z, uint32_t state, Entity *player, int can_harvest) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_bridge || !m_block_harvest || !w || w->is_remote || !player) return -1;
    mods_lock();
    r = (*env)->CallStaticIntMethod(env, g_bridge, m_block_harvest, handle, w->dimension, x, y, z, block_meta(state),
                                    player->id, can_harvest ? JNI_TRUE : JNI_FALSE);
    if (fj_check(env, "Bridge.blockHarvest")) r = BS_ID(world_get_state(w, x, y, z)) == BS_ID((BState)state) ? -1 : 1;
    mods_unlock();
    return r;
}

/* The attributes the Java class's applyEntityAttributes set, applied to a new engine entity of its type. The
 * Java side answers NaN for an attribute the class left alone. */
static void entity_created(int handle, Entity *e) {
    JNIEnv *env = fj_get_env();
    static const int ATTRS[] = {ATTR_MAX_HEALTH, ATTR_MOVEMENT_SPEED, ATTR_ATTACK_DAMAGE, ATTR_FOLLOW_RANGE,
                                ATTR_KNOCKBACK_RESISTANCE, ATTR_ARMOR, ATTR_ARMOR_TOUGHNESS};
    jfloatArray a;
    jfloat v[7];
    if (!env || !g_bridge || !e->lv) return;
    a = (jfloatArray)(*env)->CallStaticObjectMethod(env, g_bridge, m_entity_created, handle);
    if (fj_check(env, "Bridge.entityCreated") || !a) return;
    if ((*env)->GetArrayLength(env, a) >= 7) {
        (*env)->GetFloatArrayRegion(env, a, 0, 7, v);
        for (int i = 0; i < 7; i++) if (!isnan(v[i])) living_register_attr(e, ATTRS[i], (double)v[i]);
        if (!isnan(v[0])) e->health = v[0];
    }
    (*env)->DeleteLocalRef(env, a);
}

static void entity_tick(Entity *e) {
    JNIEnv *env = fj_get_env();
    const ModEntityDef *d;
    if (!env || !g_bridge || !e->type || !e->world) return;
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || d->java <= 0) return;
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_bridge, m_entity_tick, d->java, e->id, e->world->dimension,
                                 e->world->is_remote ? JNI_TRUE : JNI_FALSE);
    fj_check(env, "Bridge.entityTick");
    mods_unlock();
}

/* entity.h g_mods_entity_interact_hook / g_mods_entity_attack_hook: a player's right click on a Forge entity
 * (processInitialInteract) and its hit on one of the mod's own kind (attackEntityFrom) */
static jmethodID m_entity_interact, m_entity_attacked;

static int entity_interact(Entity *e, Entity *player, int hand) {
    JNIEnv *env = fj_get_env();
    const ModEntityDef *d;
    jboolean r;
    if (!env || !g_bridge || !m_entity_interact || !e->type || !e->world || !player) return 0;
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || d->java <= 0) return 0;
    mods_lock_forge();
    r = (*env)->CallStaticBooleanMethod(env, g_bridge, m_entity_interact, d->java, e->id, e->world->dimension, player->id, hand);
    mods_unlock();
    return !fj_check(env, "Bridge.entityInteract") && r;
}

static int entity_attacked(Entity *e, Entity *attacker, float amount) {
    JNIEnv *env = fj_get_env();
    const ModEntityDef *d;
    jboolean r;
    if (!env || !g_bridge || !m_entity_attacked || !e->type || !e->world || !attacker) return 0;
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || d->java <= 0) return 0;
    mods_lock_forge();
    r = (*env)->CallStaticBooleanMethod(env, g_bridge, m_entity_attacked, d->java, e->id, e->world->dimension, attacker->id, amount);
    mods_unlock();
    return !fj_check(env, "Bridge.entityAttacked") && r;
}

/* entity.h g_mods_entity_attack_from_hook / g_mods_entity_fall_hook: the mod's own attackEntityFrom (any damage:
 * a hit, an arrow, an explosion) and updateFallState */
static jmethodID m_entity_damaged, m_entity_fall;

static int entity_attack_from_java(Entity *e, const DamageSource *s, float amount, int *result) {
    JNIEnv *env = fj_get_env();
    const ModEntityDef *d;
    jboolean r;
    if (!env || !g_bridge || !m_entity_damaged || !e->type || !e->world || !s) return 0;
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || d->java <= 0) return 0;
    if (!(e->type->flags & ETF_JAVA) && !(d->overrides & MOD_EOV_ATTACK)) return 0;
    jstring type = fj_str(env, s->name ? s->name : "generic");
    mods_lock_forge();
    r = (*env)->CallStaticBooleanMethod(env, g_bridge, m_entity_damaged, d->java, e->id, e->world->dimension,
                                        e->world->is_remote ? JNI_TRUE : JNI_FALSE, type, s->immediate ? s->immediate->id : -1,
                                        s->source ? s->source->id : -1, (jint)s->flags, amount);
    mods_unlock();
    if (type) (*env)->DeleteLocalRef(env, type);
    if (fj_check(env, "Bridge.entityDamaged")) return 0;
    *result = r ? 1 : 0;
    return 1;
}

/* server_track.c g_sv_track_changed_hook: a mod entity's own addTrackingPlayer / removeTrackingPlayer */
extern void (*g_sv_track_changed_hook)(Entity *e, Entity *player, int added);
static jmethodID m_entity_tracked;

static void entity_tracked(Entity *e, Entity *player, int added) {
    JNIEnv *env = fj_get_env();
    const ModEntityDef *d;
    if (!env || !g_bridge || !m_entity_tracked || !e || !e->type || !e->world || !player) return;
    if (g_mods_entity_track_hook) return;   /* the entity simulation (forge_sim.inc) calls the mod's own */
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || d->java <= 0 || !(d->overrides & MOD_EOV_TRACK)) return;
    mods_lock();
    (*env)->CallStaticVoidMethod(env, g_bridge, m_entity_tracked, d->java, e->id, e->world->dimension, player->id,
                                 added ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    fj_check(env, "Bridge.entityTracked");
}

static int entity_fall_java(Entity *e, double dy, int on_ground, float *fall) {
    JNIEnv *env = fj_get_env();
    const ModEntityDef *d;
    jfloat f;
    if (!env || !g_bridge || !m_entity_fall || !e->type || !e->world) return 0;
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || d->java <= 0 || !(d->overrides & MOD_EOV_FALL)) return 0;
    mods_lock_forge();
    f = (*env)->CallStaticFloatMethod(env, g_bridge, m_entity_fall, d->java, e->id, e->world->dimension,
                                      e->world->is_remote ? JNI_TRUE : JNI_FALSE, dy, on_ground ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    if (fj_check(env, "Bridge.entityFall") || f != f) return 0;   /* NaN: the class has none after all */
    *fall = f;
    return 1;
}

/* entity.h g_mods_entity_save_hook: the Java object's writeEntityToNBT, merged into what the engine saves */
static jmethodID m_entity_save;

static void entity_save(Entity *e, Nbt *out) {
    JNIEnv *env = fj_get_env();
    const ModEntityDef *d;
    jbyteArray r;
    if (!env || !g_bridge || !m_entity_save || !e->type || !e->world) return;
    d = mods_entity_def_by_id(e->type->legacy_id);
    if (!d || d->java <= 0) return;
    mods_lock_forge();
    r = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_bridge, m_entity_save, d->java, e->id, e->world->dimension,
                                                   e->world->is_remote ? JNI_TRUE : JNI_FALSE);
    if (!fj_check(env, "Bridge.entitySave") && r) {
        jsize n = (*env)->GetArrayLength(env, r);
        if (n > 0) {
            uint8_t *data = xmalloc((size_t)n);
            (*env)->GetByteArrayRegion(env, r, 0, n, (jbyte *)data);
            Nbt *t = nbt_parse(data, (size_t)n);
            free(data);
            if (t) {
                /* a sim's Java writes all of vanilla's compound (writeEntityToNBT): what the engine keeps of the
                 * entity (its health, equipment, potions, fire, air, where it is) is the engine's to say, the rest
                 * (the mob's persistence, its AI flags, its attributes, the mod's own fields) the Java's */
                static const char *const ENGINE_KEYS[] = {
                    "id", "Pos", "Motion", "Rotation", "Health", "HurtTime", "HurtByTimestamp", "DeathTime",
                    "AbsorptionAmount", "ActiveEffects", "ArmorItems", "HandItems", "Fire", "Air", "UUIDMost",
                    "UUIDLeast", "Dimension", "PortalCooldown", "Passengers", "OnGround", "FallDistance",
                    "CustomName", "Leash", "Leashed", "FallFlying",
                };
                int sim = (e->type->flags & ETF_SIM) != 0;
                for (int i = 0; i < t->count; i++) {
                    Nbt *c = t->children[i];
                    int engine = 0;
                    for (size_t k = 0; sim && c->name && k < sizeof ENGINE_KEYS / sizeof ENGINE_KEYS[0]; k++)
                        if (!strcmp(c->name, ENGINE_KEYS[k])) engine = 1;
                    if (engine) continue;
                    nbt_add(out, c);
                    t->children[i] = NULL;
                }
                t->count = 0;
                nbt_free(t);
            }
        }
    }
    if (r) (*env)->DeleteLocalRef(env, r);
    mods_unlock();
}

/* ------------------------------------------------------------------ the callbacks: screens (slopcraft.forge.Guis) */

static jclass g_guis;
static jmethodID m_w_read, m_w_write, m_w_valid, m_w_limit, m_w_interact, m_w_closed;
static jmethodID m_c_open, m_c_draw, m_c_mouse, m_c_key, m_c_tick, m_c_resize, m_c_closed, m_c_drag, m_c_wheel, m_c_pauses;

/* server: the mod's Container behind a GUI_FORGE window (server_window.c) */
static uint8_t *w_read(int handle, int tick, size_t *len) {
    JNIEnv *env = fj_get_env();
    jbyteArray a;
    uint8_t *out = NULL;
    *len = 0;
    if (!env || !g_guis) return NULL;
    a = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_guis, m_w_read, handle, tick ? JNI_TRUE : JNI_FALSE);
    if (fj_check(env, "Guis.windowRead") || !a) return NULL;
    jsize n = (*env)->GetArrayLength(env, a);
    if (n > 0) {
        out = xmalloc((size_t)n);
        (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)out);
        *len = (size_t)n;
    }
    (*env)->DeleteLocalRef(env, a);
    return out;
}

static void w_write(int handle, const uint8_t *nbt, size_t len) {
    JNIEnv *env = fj_get_env();
    jbyteArray a;
    if (!env || !g_guis) return;
    a = (*env)->NewByteArray(env, (jsize)len);
    if (!a) { fj_check(env, "NewByteArray"); return; }
    (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)nbt);
    (*env)->CallStaticVoidMethod(env, g_guis, m_w_write, handle, a);
    fj_check(env, "Guis.windowWrite");
    (*env)->DeleteLocalRef(env, a);
}

/* a click a mod's Container takes itself (it overrides slotClick): {result, cursor} as NBT, or null for the engine's */
static jmethodID m_w_click;
static int w_click(int handle, int slot, int button, int mode, ItemStack *cursor, ItemStack *got) {
    JNIEnv *env = fj_get_env();
    jbyteArray a;
    jobjectArray r;
    if (!env || !g_guis || !m_w_click) return 0;
    a = stack_bytes(env, cursor);
    mods_lock_forge();
    r = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_guis, m_w_click, handle, slot, button, mode, a);
    mods_unlock();
    if (a) (*env)->DeleteLocalRef(env, a);
    if (fj_check(env, "Guis.windowClick") || !r) return 0;
    for (int i = 0; i < 2; i++) {
        jbyteArray b = (jbyteArray)(*env)->GetObjectArrayElement(env, r, i);
        jsize n = b ? (*env)->GetArrayLength(env, b) : 0;
        ItemStack st;
        memset(&st, 0, sizeof st);
        if (n > 0) {
            uint8_t *buf = xmalloc((size_t)n);
            Nbt *c;
            (*env)->GetByteArrayRegion(env, b, 0, n, (jbyte *)buf);
            c = nbt_parse(buf, (size_t)n);
            if (c) { st = stack_from_nbt(c); nbt_free(c); }
            free(buf);
        }
        if (b) (*env)->DeleteLocalRef(env, b);
        if (i == 0) *got = st;
        else { stack_free(cursor); *cursor = st; }
    }
    (*env)->DeleteLocalRef(env, r);
    return 1;
}

static int w_valid(int handle, int ordinal, const ItemStack *st) {
    JNIEnv *env = fj_get_env();
    jbyteArray a;
    jboolean r;
    if (!env || !g_guis) return 1;
    a = stack_bytes(env, st);
    r = (*env)->CallStaticBooleanMethod(env, g_guis, m_w_valid, handle, ordinal, a);
    if (a) (*env)->DeleteLocalRef(env, a);
    if (fj_check(env, "Guis.windowValid")) return 0;
    return r ? 1 : 0;
}

static int w_limit(int handle, int ordinal) {
    JNIEnv *env = fj_get_env();
    jbyteArray a;
    jint r;
    if (!env || !g_guis) return 64;
    a = (*env)->NewByteArray(env, 0);
    r = (*env)->CallStaticIntMethod(env, g_guis, m_w_limit, handle, ordinal, a);
    if (a) (*env)->DeleteLocalRef(env, a);
    if (fj_check(env, "Guis.windowLimit")) return 64;
    return r > 0 ? r : 64;
}

static jmethodID m_w_can_take;
static int w_can_take(int handle, int ordinal) {
    JNIEnv *env = fj_get_env();
    jboolean r;
    if (!env || !g_guis || !m_w_can_take) return 1;
    r = (*env)->CallStaticBooleanMethod(env, g_guis, m_w_can_take, handle, ordinal);
    if (fj_check(env, "Guis.windowCanTake")) return 1;
    return r ? 1 : 0;
}

static int w_interact(int handle) {
    JNIEnv *env = fj_get_env();
    jboolean r;
    if (!env || !g_guis) return 1;
    r = (*env)->CallStaticBooleanMethod(env, g_guis, m_w_interact, handle);
    if (fj_check(env, "Guis.windowCanInteract")) return 0;
    return r ? 1 : 0;
}

static void w_closed(int handle) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_guis) return;
    (*env)->CallStaticVoidMethod(env, g_guis, m_w_closed, handle);
    fj_check(env, "Guis.windowClosed");
}

/* client: FML's OpenGui arrived (net_client.c); the mod's client element becomes the screen */
static void c_open(Game *g, int window, const char *mod, int gui, int x, int y, int z) {
    JNIEnv *env = fj_get_env();
    jstring jm;
    jintArray a;
    jint *v;
    jsize n;
    Screen *s = NULL;
    if (!env || !g_guis || !g->player || !g->world) return;
    jm = fj_str(env, mod);
    a = (jintArray)(*env)->CallStaticObjectMethod(env, g_guis, m_c_open, window, jm, gui, x, y, z, g->world->dimension,
                                                  g->player->e.id, g->scaled_width, g->scaled_height);
    if (jm) (*env)->DeleteLocalRef(env, jm);
    if (fj_check(env, "Guis.clientOpen") || !a) { net_send_close_window(window); return; }
    n = (*env)->GetArrayLength(env, a);
    v = (*env)->GetIntArrayElements(env, a, NULL);
    if (v && n >= 5) {
        int count = v[4];
        if (v[1] && n >= 5 + count * 3) {
            int *slots = xmalloc(sizeof(int) * (size_t)(count * 3 + 1));
            for (int i = 0; i < count * 3; i++) slots[i] = v[5 + i];
            s = net_gui_forge_container(g, window, v[0], v[2], v[3], slots, count);
            free(slots);
        } else if (!v[1]) {
            s = net_gui_forge_screen(g, v[0]);
        } else if (v[1] == 2) {
            /* vanilla's GuiCrafting over the mod's ContainerWorkbench: the engine's crafting table screen of the
             * window, as SPacketOpenWindow's "minecraft:crafting_table" opens it [fgmisc] */
            (*env)->ReleaseIntArrayElements(env, a, v, JNI_ABORT);
            (*env)->DeleteLocalRef(env, a);
            net_client_open_window(g, window, "minecraft:crafting_table", i18n("container.crafting"), 0, 0);
            return;
        } else if (v[1] == 3) {
            /* a GuiOpenEvent handler swapped in one of vanilla's own screens, which the engine has put up already */
            (*env)->ReleaseIntArrayElements(env, a, v, JNI_ABORT);
            (*env)->DeleteLocalRef(env, a);
            return;
        }
    }
    if (v) (*env)->ReleaseIntArrayElements(env, a, v, JNI_ABORT);
    (*env)->DeleteLocalRef(env, a);
    if (s) {
        g_forge_screen_event_posted = 1;   /* Guis.clientOpen posted GuiOpenEvent for this screen already */
        game_display_screen(g, s);
        g_forge_screen_event_posted = 0;
    } else {
        net_send_close_window(window);     /* no screen: the mod has none, or a GuiOpenEvent handler cancelled it */
    }
}

/* A texture a screen bound, as the engine's path: "minecraft:" goes, and another namespace moves after the first
 * segment, which is where the mod layer looks for it (mods.c, split_mod_path). */
static void texture_path(const char *loc, char *out, size_t n) {
    const char *colon = strchr(loc, ':');
    if (!colon) { snprintf(out, n, "%s", loc); return; }
    if ((size_t)(colon - loc) == 9 && !strncmp(loc, "minecraft", 9)) { snprintf(out, n, "%s", colon + 1); return; }
    const char *path = colon + 1, *slash = strchr(path, '/');
    if (slash) snprintf(out, n, "%.*s/%.*s/%s", (int)(slash - path), path, (int)(colon - loc), loc, slash + 1);
    else snprintf(out, n, "%s", path);
}

static float fbits(jint v) { float f; memcpy(&f, &v, sizeof f); return f; }

/* One layer of a mod's screen: the drawing calls it made (slopcraft.forge.GuiOps), replayed with the engine's own
 * GUI drawing in the same frame. */
static void c_draw(int handle, int layer, int mx, int my, float partial) {
    JNIEnv *env = fj_get_env();
    jobjectArray res;
    if (!env || !g_guis) return;
    res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_guis, m_c_draw, handle, layer, mx, my, partial);
    if (fj_check(env, "Guis.clientDraw") || !res) return;
    forge_gui_replay(env, res, 1);
    (*env)->DeleteLocalRef(env, res);
}

/* A GuiOps recording ({int[] ops, String[] strings} at res[0] and res[strings_at]), replayed with the engine's GUI
 * drawing: a screen's layers, and what mods draw over the HUD (forge_ext.c). */
/* A GUI recording is replayed in one piece when the mod's drawing is over, or in pieces when the mod's own GL calls
 * come between (slopcraft.forge.client.GLBridge.flush: what was recorded before such a call is drawn first). The
 * pieces of one drawing share its matrix stack and texture switch, and the matrix the drawing started at, which an
 * item drawn under a mod's own model matrix is placed against (ITEM_MODEL). */
/* A GUI drawing's replay, which may come in chunks (a mod's own GL call between them draws what came before):
 * the engine's matrices as it began, the matrix mode the drawing is in (a minimap sets a projection of its own in
 * the window's pixels) and how deep it has pushed each stack */
static struct {
    int active, depth, tex, mode, pdepth, tdepth, moved, blendset;
    GLfloat base[16], proj[16], texm[16];
} g_gr;

static void gui_replay_begin(void) {
    g_gr.active = 1;
    g_gr.depth = g_gr.pdepth = g_gr.tdepth = g_gr.moved = g_gr.blendset = 0;
    g_gr.tex = 1;
    g_gr.mode = GL_MODELVIEW;
    /* the state a drawing may change (depth, alpha, blend, colour mask, the capabilities, the fog), back at its end */
    glPushAttrib(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT | GL_FOG_BIT);
    mods_draw_gui_begin();   /* r4: the texture units past 0 and the light map (mods_draw.c) */
    glGetFloatv(GL_MODELVIEW_MATRIX, g_gr.base);
    glGetFloatv(GL_PROJECTION_MATRIX, g_gr.proj);
    glGetFloatv(GL_TEXTURE_MATRIX, g_gr.texm);
}

/* the inverse of an affine column-major 4x4 (a GUI's base matrix): its 3x3 part inverted, then the translation */
static int mat_affine_inverse(const GLfloat *m, GLfloat *out) {
    float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
    float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (det > -1e-12f && det < 1e-12f) return 0;
    float r = 1.0f / det;
    float inv[9] = {(e * i - f * h) * r, (c * h - b * i) * r, (b * f - c * e) * r,
                    (f * g - d * i) * r, (a * i - c * g) * r, (c * d - a * f) * r,
                    (d * h - e * g) * r, (b * g - a * h) * r, (a * e - b * d) * r};
    memset(out, 0, 16 * sizeof *out);
    for (int row = 0; row < 3; row++)
        for (int col = 0; col < 3; col++) out[col * 4 + row] = inv[row * 3 + col];
    for (int row = 0; row < 3; row++)
        out[12 + row] = -(inv[row * 3] * m[12] + inv[row * 3 + 1] * m[13] + inv[row * 3 + 2] * m[14]);
    out[15] = 1.0f;
    return 1;
}

void forge_gui_replay_chunk(JNIEnv *env, jobjectArray res, int strings_at) {
    jintArray ja;
    jobjectArray js;
    jint *op;
    jsize n, ns;
    if (!g_gr.active) gui_replay_begin();
    int depth = g_gr.depth, tex = g_gr.tex;   /* tex: the mod's GlStateManager texture switch, which a Tessellator batch follows */
    ja = (jintArray)(*env)->GetObjectArrayElement(env, res, 0);
    js = (jobjectArray)(*env)->GetObjectArrayElement(env, res, strings_at);
    n = ja ? (*env)->GetArrayLength(env, ja) : 0;
    ns = js ? (*env)->GetArrayLength(env, js) : 0;
    op = n ? (*env)->GetIntArrayElements(env, ja, NULL) : NULL;
    char **strs = ns ? xcalloc((size_t)ns, sizeof *strs) : NULL;
    for (jsize i = 0; i < ns; i++) {
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, js, i);
        const char *u = s ? (*env)->GetStringUTFChars(env, s, NULL) : NULL;
        strs[i] = xstrdup(u ? u : "");
        if (u) (*env)->ReleaseStringUTFChars(env, s, u);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
#define STR(k) ((k) >= 0 && (k) < ns ? strs[(k)] : "")
    glEnable(GL_TEXTURE_2D);
    for (jsize i = 0; op && i < n;) {
        switch (op[i]) {
        case 1:                                                     /* BIND loc */
            /* the block atlas (an item or block sprite drawn on a screen), a resource, a mod's own texture - a
             * framebuffer's it draws into and then onto the screen - or the frame's pixels (mods_texture_bind) */
            mods_texture_bind(STR(op[i + 1]));
            i += 2;
            break;
        case 2: mods_draw_gui_color(fbits(op[i + 1]), fbits(op[i + 2]), fbits(op[i + 3]), fbits(op[i + 4])); i += 5; break;
        case 3:                                                     /* BLIT x y u v uw vh w h tw th */
            gui_draw_tex_scaled(op[i + 1], op[i + 2], fbits(op[i + 3]), fbits(op[i + 4]), op[i + 7], op[i + 8],
                                op[i + 5], op[i + 6], fbits(op[i + 9]), fbits(op[i + 10]));
            i += 11;
            break;
        case 4: gui_draw_rect(op[i + 1], op[i + 2], op[i + 3], op[i + 4], (uint32_t)op[i + 5]); glEnable(GL_TEXTURE_2D); i += 6; break;
        case 5: gui_draw_gradient(op[i + 1], op[i + 2], op[i + 3], op[i + 4], (uint32_t)op[i + 5], (uint32_t)op[i + 6]); glEnable(GL_TEXTURE_2D); i += 7; break;
        case 15: tex = op[i + 1] != 0; i += 2; break;              /* TEXTURE on */
        case 6: {                                                   /* TEXT s x y color shadow */
            uint32_t color = (uint32_t)op[i + 4];
            if (op[i + 5]) font_draw_shadow(STR(op[i + 1]), fbits(op[i + 2]), fbits(op[i + 3]), color);
            else font_draw(STR(op[i + 1]), fbits(op[i + 2]), fbits(op[i + 3]), color);
            glColor4f(1, 1, 1, 1);
            i += 6;
            break;
        }
        case 7: {                                                   /* ITEM id count damage x y overlay text */
            ItemStack st = stack_make(op[i + 1], op[i + 2], op[i + 3]);
            const char *t = STR(op[i + 7]);
            if (op[i + 6]) gui_draw_item_with_text(&st, op[i + 4], op[i + 5], t[0] ? t : NULL);
            else gui_draw_item(&st, op[i + 4], op[i + 5]);
            stack_free(&st);
            glColor4f(1, 1, 1, 1);
            i += 8;
            break;
        }
        case 8:                                                     /* PUSH, on the stack of the current mode */
            if (g_gr.mode == GL_PROJECTION) { if (g_gr.pdepth < 1) { glPushMatrix(); g_gr.pdepth++; } }
            else if (g_gr.mode == GL_TEXTURE) { if (g_gr.tdepth < 1) { glPushMatrix(); g_gr.tdepth++; } }
            else { glPushMatrix(); depth++; }
            i += 1;
            break;
        case 9:                                                     /* POP */
            if (g_gr.mode == GL_PROJECTION) { if (g_gr.pdepth > 0) { glPopMatrix(); g_gr.pdepth--; } }
            else if (g_gr.mode == GL_TEXTURE) { if (g_gr.tdepth > 0) { glPopMatrix(); g_gr.tdepth--; } }
            else if (depth > 0) { glPopMatrix(); depth--; }
            i += 1;
            break;
        case 18: {                                                  /* MATRIX_MODE m */
            GLenum m = (GLenum)op[i + 1];
            if (m == GL_MODELVIEW || m == GL_PROJECTION || m == GL_TEXTURE) { glMatrixMode(m); g_gr.mode = (int)m; g_gr.moved = 1; }
            i += 2;
            break;
        }
        case 19: glLoadIdentity(); g_gr.moved = 1; i += 1; break;  /* LOAD_IDENTITY */
        case 20:                                                    /* RESET_VIEW: the engine's HUD projection and matrix */
            glMatrixMode(GL_PROJECTION);
            glLoadMatrixf(g_gr.proj);
            glMatrixMode(GL_MODELVIEW);
            glLoadMatrixf(g_gr.base);
            g_gr.mode = GL_MODELVIEW;
            i += 1;
            break;
        case 10: glTranslatef(fbits(op[i + 1]), fbits(op[i + 2]), fbits(op[i + 3])); i += 4; break;
        case 11: glScalef(fbits(op[i + 1]), fbits(op[i + 2]), fbits(op[i + 3])); i += 4; break;
        case 12:
            if (op[i + 1]) { glEnable(GL_BLEND); if (!g_gr.blendset) glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }
            else glDisable(GL_BLEND);
            i += 2;
            break;
        case 21: {                                                  /* CAPABILITY cap on: depth test, alpha test, culling */
            GLenum cap = (GLenum)op[i + 1];
            /* r4: the fog, and texturing on a unit past 0 (unit 0's is the TEXTURE switch) */
            if (cap == GL_DEPTH_TEST || cap == GL_ALPHA_TEST || cap == GL_CULL_FACE || cap == GL_FOG ||
                (cap == GL_TEXTURE_2D && mods_draw_gui_unit_now() != 0)) {
                if (op[i + 2]) glEnable(cap);
                else glDisable(cap);
            }
            i += 3;
            break;
        }
        case 22: glDepthFunc((GLenum)op[i + 1]); i += 2; break;   /* DEPTH_FUNC */
        case 23: glDepthMask(op[i + 1] ? GL_TRUE : GL_FALSE); i += 2; break;
        case 24: glColorMask((op[i + 1] & 1) != 0, (op[i + 1] & 2) != 0, (op[i + 1] & 4) != 0, (op[i + 1] & 8) != 0); i += 2; break;
        case 25: {                                                  /* CLEAR: the depth and stencil buffers, never the frame */
            GLbitfield mask = (GLbitfield)op[i + 1] & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
            /* ... but all of a framebuffer of a mod's own, which it clears before drawing into it (Framebuffer.
             * framebufferClear on a minimap's) */
            if (op[i + 1] & GL_COLOR_BUFFER_BIT) {
                GLint fb = 0;
                glGetIntegerv(0x8CA6, &fb);                         /* GL_FRAMEBUFFER_BINDING: 0 without framebuffers */
                if ((unsigned)fb != mods_frame_framebuffer()) mask |= GL_COLOR_BUFFER_BIT;
            }
            if (mask) glClear(mask);
            i += 2;
            break;
        }
        case 26: glAlphaFunc((GLenum)op[i + 1], fbits(op[i + 2])); i += 3; break;
        case 27: glBlendFunc((GLenum)op[i + 1], (GLenum)op[i + 2]); g_gr.blendset = 1; i += 3; break;
        case 29:                                                    /* CALL_GL_LIST id: a mod's own GL, compiled */
            if (g_mods_draw_raw_hook) g_mods_draw_raw_hook();
            if (op[i + 1] > 0) glCallList((GLuint)op[i + 1]);
            glEnable(GL_TEXTURE_2D);
            i += 2;
            break;
        case 30: mods_draw_std_lighting(op[i + 1]); i += 2; break; /* STD_LIGHTING kind (RenderHelper) */
        case 28: {                                                  /* BLEND_FUNC_SEPARATE src dst srcA dstA */
            typedef void (APIENTRY *SepFn)(GLenum, GLenum, GLenum, GLenum);
            static SepFn sep;
            static int looked;
            if (!looked) {
                looked = 1;
                /* by the version or the extension string: GLX answers any name with a stub */
                sep = (SepFn)(uintptr_t)gl_proc_checked(gl_caps()->version >= 14, "glBlendFuncSeparate",
                                                        gl_caps()->blend_func_separate, "glBlendFuncSeparateEXT");
            }
            if (sep) sep((GLenum)op[i + 1], (GLenum)op[i + 2], (GLenum)op[i + 3], (GLenum)op[i + 4]);
            else glBlendFunc((GLenum)op[i + 1], (GLenum)op[i + 2]);
            g_gr.blendset = 1;
            i += 5;
            break;
        }
        case 13: {                                                  /* VERTICES mode fmt count floats... (Tessellator) */
            static const GLenum MODES[8] = {GL_POINTS, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP,
                                            GL_TRIANGLE_FAN, GL_QUADS};
            int mode = op[i + 1] & 7, fmt = op[i + 2], cnt = op[i + 3];
            int per = mods_draw_vertex_floats(fmt);
            if (i + 4 + (jsize)cnt * per > n) { i = n; break; }
            /* r4: as the world replay draws a batch - the light map coordinates a vertex carries on unit 1 when the
             * light map is on, a model's normals lit on a screen - from the floats as they were recorded */
            static float *fv;
            static size_t fv_cap;
            size_t nf = (size_t)cnt * (size_t)per;
            if (nf > fv_cap) { fv_cap = nf; fv = xrealloc(fv, sizeof(float) * fv_cap); }
            memcpy(fv, op + i + 4, sizeof(float) * nf);
            if (!tex) glDisable(GL_TEXTURE_2D);
            mods_draw_gui_vertices(MODES[mode], fmt, fv, cnt);
            glEnable(GL_TEXTURE_2D);      /* the engine's own drawing (text, items, blits) keeps it on */
            /* the colour stays as the vertices left it, or as it was: a mod that set it once draws the next batch in
             * it too (WorldVertexBufferUploader leaves GL's colour to the arrays) */
            i += 4 + cnt * per;
            break;
        }
        case 14: glRotatef(fbits(op[i + 1]), fbits(op[i + 2]), fbits(op[i + 3]), fbits(op[i + 4])); i += 5; break;
        case 16: {                                                  /* ITEM_MODEL id count damage */
            /* RenderItem.renderItem(stack, model) under the matrix a mod set up for the model's unit cube (JEI's
             * item list): the engine's 16x16 icon where that cube's centre lands, in the drawing's own coordinates */
            GLfloat m[16], inv[16];
            glGetFloatv(GL_MODELVIEW_MATRIX, m);
            float ex = m[0] * 0.5f + m[4] * 0.5f + m[8] * 0.5f + m[12];
            float ey = m[1] * 0.5f + m[5] * 0.5f + m[9] * 0.5f + m[13];
            float ez = m[2] * 0.5f + m[6] * 0.5f + m[10] * 0.5f + m[14];
            if (mat_affine_inverse(g_gr.base, inv)) {
                float gx = inv[0] * ex + inv[4] * ey + inv[8] * ez + inv[12];
                float gy = inv[1] * ex + inv[5] * ey + inv[9] * ez + inv[13];
                ItemStack st = stack_make(op[i + 1], op[i + 2], op[i + 3]);
                glPushMatrix();
                glLoadMatrixf(g_gr.base);
                gui_draw_item(&st, (int)floorf(gx - 8.0f + 0.5f), (int)floorf(gy - 8.0f + 0.5f));
                glPopMatrix();
                stack_free(&st);
                glColor4f(1, 1, 1, 1);
            }
            i += 4;
            break;
        }
        /* r4: the texture unit, the light map, a unit's coordinates, the fog */
        case 31: mods_draw_gui_unit(op[i + 1] - 0x84C0); i += 2; break;          /* ACTIVE_TEXTURE GL_TEXTURE0 + n */
        case 32: mods_draw_gui_lightmap(op[i + 1] != 0); i += 2; break;          /* LIGHTMAP on */
        case 33: mods_draw_gui_multi_tex_coord(op[i + 1] - 0x84C0, fbits(op[i + 2]), fbits(op[i + 3])); i += 4; break;
        case 34: {                                                  /* FOG mode start end density (0 / negative: unchanged) */
            float start = fbits(op[i + 2]), end = fbits(op[i + 3]), density = fbits(op[i + 4]);
            if (op[i + 1]) glFogi(GL_FOG_MODE, op[i + 1]);
            if (start >= 0.0f) glFogf(GL_FOG_START, start);
            if (end >= 0.0f) glFogf(GL_FOG_END, end);
            if (density >= 0.0f) glFogf(GL_FOG_DENSITY, density);
            i += 5;
            break;
        }
        case 35: glFogi((GLenum)op[i + 1], op[i + 2]); i += 3; break;           /* FOGI pname param */
        case 36: glFogf((GLenum)op[i + 1], fbits(op[i + 2])); i += 3; break;    /* FOGF pname f */
        case 37: {                                                  /* FOGV pname f4 (the fog colour) */
            GLfloat v[4] = {fbits(op[i + 2]), fbits(op[i + 3]), fbits(op[i + 4]), fbits(op[i + 5])};
            glFogfv((GLenum)op[i + 1], v);
            i += 6;
            break;
        }
        case 17: {                                                  /* MULT 16 floats */
            GLfloat m[16];
            for (int k = 0; k < 16; k++) m[k] = fbits(op[i + 1 + k]);
            glMultMatrixf(m);
            i += 17;
            break;
        }
        default: i = n; break;                                     /* an op this build does not know: stop */
        }
    }
#undef STR
    g_gr.depth = depth;
    g_gr.tex = tex;
    /* the texture switch as GL state where the piece ends: a mod's own GL call comes next (client arrays it draws
     * itself, untextured where it turned texturing off) */
    if (tex) glEnable(GL_TEXTURE_2D);
    else glDisable(GL_TEXTURE_2D);
    if (op) (*env)->ReleaseIntArrayElements(env, ja, op, JNI_ABORT);
    for (jsize i = 0; i < ns; i++) free(strs[i]);
    free(strs);
    if (ja) (*env)->DeleteLocalRef(env, ja);
    if (js) (*env)->DeleteLocalRef(env, js);
}

/* the drawing is over: the matrices it pushed and left are popped, its colour reset, and what a mod's own GL
 * changed on the way is put back (forge_gl_settle) */
void forge_gui_replay_end(void) {
    if (g_gr.active) {
        /* a mod's own GL first (its saved state is newer than the drawing's), then the drawing's */
        forge_gl_settle();
        if (g_gr.pdepth > 0) { glMatrixMode(GL_PROJECTION); while (g_gr.pdepth-- > 0) glPopMatrix(); }
        if (g_gr.tdepth > 0) { glMatrixMode(GL_TEXTURE); while (g_gr.tdepth-- > 0) glPopMatrix(); }
        glMatrixMode(GL_MODELVIEW);
        while (g_gr.depth-- > 0) glPopMatrix();
        /* the engine's matrices as the drawing found them (a projection of the drawing's own, a mod's GL) */
        glMatrixMode(GL_PROJECTION);
        glLoadMatrixf(g_gr.proj);
        glMatrixMode(GL_TEXTURE);
        glLoadMatrixf(g_gr.texm);
        glMatrixMode(GL_MODELVIEW);
        glLoadMatrixf(g_gr.base);
        mods_draw_gui_end();     /* r4: the units' texture matrices and texturing, the light map off */
        glPopAttrib();
        glColor4f(1, 1, 1, 1);
        g_gr.active = 0;
        g_gr.depth = g_gr.pdepth = g_gr.tdepth = g_gr.moved = 0;
    }
    forge_gl_settle();
}

void forge_gui_replay(JNIEnv *env, jobjectArray res, int strings_at) {
    forge_gui_replay_chunk(env, res, strings_at);
    forge_gui_replay_end();
}

static int c_mouse(int handle, int x, int y, int button, int down) {
    JNIEnv *env = fj_get_env();
    jboolean r;
    if (!env || !g_guis) return 0;
    r = (*env)->CallStaticBooleanMethod(env, g_guis, m_c_mouse, handle, x, y, button, down ? JNI_TRUE : JNI_FALSE);
    if (fj_check(env, "Guis.clientMouse")) return 0;
    return r ? 1 : 0;
}

static int c_key(int handle, uint32_t chr, int key) {
    JNIEnv *env = fj_get_env();
    jboolean r;
    if (!env || !g_guis) return 0;
    r = (*env)->CallStaticBooleanMethod(env, g_guis, m_c_key, handle, (jchar)(chr < 0x10000 ? chr : 0), key);
    if (fj_check(env, "Guis.clientKey")) return 0;
    return r ? 1 : 0;
}

static void c_tick(int handle) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_guis) return;
    (*env)->CallStaticVoidMethod(env, g_guis, m_c_tick, handle);
    fj_check(env, "Guis.clientTick");
}

static void c_resize(int handle, int w, int h) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_guis) return;
    (*env)->CallStaticVoidMethod(env, g_guis, m_c_resize, handle, w, h);
    fj_check(env, "Guis.clientResize");
}

static void c_drag(int handle, int x, int y, int button) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_guis) return;
    (*env)->CallStaticVoidMethod(env, g_guis, m_c_drag, handle, x, y, button);
    fj_check(env, "Guis.clientDrag");
}

static void c_wheel(int handle, int x, int y, int notches) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_guis) return;
    (*env)->CallStaticVoidMethod(env, g_guis, m_c_wheel, handle, x, y, notches);
    fj_check(env, "Guis.clientWheel");
}

static int c_pauses(int handle) {
    JNIEnv *env = fj_get_env();
    jboolean r;
    if (!env || !g_guis) return 0;
    r = (*env)->CallStaticBooleanMethod(env, g_guis, m_c_pauses, handle);
    if (fj_check(env, "Guis.clientPauses")) return 0;
    return r ? 1 : 0;
}

static jmethodID m_c_slot;
static void c_slot(int handle, int index, const ItemStack *st) {
    JNIEnv *env = fj_get_env();
    jbyteArray b;
    Nbt *c;
    uint8_t *data;
    size_t len = 0;
    if (!env || !g_guis || !m_c_slot) return;
    c = stack_to_nbt(st, "");
    data = nbt_serialize(c, &len);
    nbt_free(c);
    b = (*env)->NewByteArray(env, (jsize)len);
    if (b && data) (*env)->SetByteArrayRegion(env, b, 0, (jsize)len, (const jbyte *)data);
    free(data);
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_guis, m_c_slot, handle, index, b);
    fj_check(env, "Guis.clientSlot");
    mods_unlock();
    if (b) (*env)->DeleteLocalRef(env, b);
}

static jmethodID m_c_slot_rule;
static int c_slot_rule(int handle, int index, int op, const ItemStack *st) {
    JNIEnv *env = fj_get_env();
    jbyteArray a;
    jint r;
    int fallback = op == 1 ? 64 : 1;
    if (!env || !g_guis || !m_c_slot_rule) return fallback;
    a = st ? stack_bytes(env, st) : (*env)->NewByteArray(env, 0);
    mods_lock_forge();
    r = (*env)->CallStaticIntMethod(env, g_guis, m_c_slot_rule, handle, index, op, a);
    mods_unlock();
    if (a) (*env)->DeleteLocalRef(env, a);
    if (fj_check(env, "Guis.clientSlotRule") || r < 0) return fallback;
    return (int)r;
}

static void c_closed(int handle) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_guis) return;
    (*env)->CallStaticVoidMethod(env, g_guis, m_c_closed, handle);
    fj_check(env, "Guis.clientClosed");
}

static int install_guis(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Guis");
    if (!c) { fj_check(env, "finding slopcraft.forge.Guis"); return 0; }
    g_guis = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
#define SM(v, n, s) if (!((v) = (*env)->GetStaticMethodID(env, g_guis, (n), (s)))) { fj_check(env, "Guis." n); return 0; }
    SM(m_w_read, "windowRead", "(IZ)[B");
    SM(m_w_write, "windowWrite", "(I[B)V");
    SM(m_w_valid, "windowValid", "(II[B)Z");
    SM(m_w_limit, "windowLimit", "(II[B)I");
    SM(m_w_interact, "windowCanInteract", "(I)Z");
    SM(m_w_closed, "windowClosed", "(I)V");
    SM(m_c_open, "clientOpen", "(ILjava/lang/String;IIIIIIII)[I");
    SM(m_c_draw, "clientDraw", "(IIIIF)[Ljava/lang/Object;");
    SM(m_c_mouse, "clientMouse", "(IIIIZ)Z");
    SM(m_c_key, "clientKey", "(ICI)Z");
    SM(m_c_tick, "clientTick", "(I)V");
    SM(m_c_resize, "clientResize", "(III)V");
    SM(m_c_closed, "clientClosed", "(I)V");
    SM(m_c_drag, "clientDrag", "(IIII)V");
    SM(m_c_wheel, "clientWheel", "(IIII)V");
    SM(m_c_pauses, "clientPauses", "(I)Z");
#undef SM
    m_c_slot_rule = (*env)->GetStaticMethodID(env, g_guis, "clientSlotRule", "(III[B)I");
    if (m_c_slot_rule) g_net_forge_gui_hooks.slot_rule = c_slot_rule;
    else fj_check(env, "Guis.clientSlotRule");
    m_w_can_take = (*env)->GetStaticMethodID(env, g_guis, "windowCanTake", "(II)Z");
    if (m_w_can_take) g_sv_forge_window_hooks.can_take = w_can_take;
    else fj_check(env, "Guis.windowCanTake");
    m_c_slot = (*env)->GetStaticMethodID(env, g_guis, "clientSlot", "(II[B)V");
    if (m_c_slot) g_net_forge_gui_hooks.slot = c_slot;
    else fj_check(env, "Guis.clientSlot");
    g_sv_forge_window_hooks.read = w_read;
    g_sv_forge_window_hooks.write = w_write;
    g_sv_forge_window_hooks.valid = w_valid;
    g_sv_forge_window_hooks.limit = w_limit;
    g_sv_forge_window_hooks.can_interact = w_interact;
    g_sv_forge_window_hooks.closed = w_closed;
    m_w_click = (*env)->GetStaticMethodID(env, g_guis, "windowClick", "(IIII[B)[[B");
    if (m_w_click) g_sv_forge_window_hooks.click = w_click;
    else fj_check(env, "Guis.windowClick");
    g_net_forge_gui_hooks.draw = c_draw;
    g_net_forge_gui_hooks.mouse = c_mouse;
    g_net_forge_gui_hooks.key = c_key;
    g_net_forge_gui_hooks.tick = c_tick;
    g_net_forge_gui_hooks.resize = c_resize;
    g_net_forge_gui_hooks.closed = c_closed;
    g_net_forge_gui_hooks.drag = c_drag;
    g_net_forge_gui_hooks.wheel = c_wheel;
    g_net_forge_gui_hooks.pauses = c_pauses;
    g_net_forge_open_gui = c_open;
    return 1;
}

/* ------------------------------------------------------------------ install */

/* Called from forge_boot once the JVM is up. The bridge is optional: a shim built without the libraries (no
 * slopcraft.forge.NativeBridge in it) runs the loader and the lifecycle, and nothing here is installed. */
void forge_bridge_register(void) { g_forge_bridge_install = forge_bridge_install; }

/* ------------------------------------------------------------------ a Forge item answers for itself (item.h ItemModHooks)
 * slopcraft.forge.Items: its name, tooltip, durability bar, mining speed and harvest, stack limit, onItemUseFirst.
 * The stack crosses as NBT, as the inventories' stacks do. */

static jclass g_items;
static jmethodID m_it_name, m_it_info, m_it_bar, m_it_speed, m_it_harvest, m_it_limit, m_it_use_first;

static int it_name(const ItemStack *s, char *out, int len) {
    JNIEnv *env = fj_get_env();
    jstring r;
    int ok = 0;
    if (!env || !g_items) return 0;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (jstring)(*env)->CallStaticObjectMethod(env, g_items, m_it_name, b);
    (*env)->DeleteLocalRef(env, b);
    if (!fj_check(env, "Items.name") && r) { jcopy(env, r, out, (size_t)len); ok = out[0] != 0; }
    if (r) (*env)->DeleteLocalRef(env, r);
    mods_unlock();
    return ok;
}

static int it_info(const ItemStack *s, int advanced, char lines[][128], int max, int *count) {
    JNIEnv *env = fj_get_env();
    jobjectArray r;
    int n = 0;
    if (!env || !g_items) return 0;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_items, m_it_info, b, advanced ? JNI_TRUE : JNI_FALSE);
    (*env)->DeleteLocalRef(env, b);
    if (fj_check(env, "Items.info") || !r) { mods_unlock(); return 0; }
    jsize k = (*env)->GetArrayLength(env, r);
    for (jsize i = 0; i < k && n < max; i++) {
        jstring line = (jstring)(*env)->GetObjectArrayElement(env, r, i);
        if (line) { jcopy(env, line, lines[n++], 128); (*env)->DeleteLocalRef(env, line); }
    }
    (*env)->DeleteLocalRef(env, r);
    mods_unlock();
    *count = n;
    return 1;
}

static int it_bar(const ItemStack *s, int *show, float *health, uint32_t *rgb) {
    JNIEnv *env = fj_get_env();
    jintArray r;
    jint v[3];
    if (!env || !g_items) return 0;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (jintArray)(*env)->CallStaticObjectMethod(env, g_items, m_it_bar, b);
    (*env)->DeleteLocalRef(env, b);
    if (fj_check(env, "Items.bar") || !r) { mods_unlock(); return 0; }
    (*env)->GetIntArrayRegion(env, r, 0, 3, v);
    (*env)->DeleteLocalRef(env, r);
    mods_unlock();
    *show = v[0];
    *health = (float)v[1] / 10000.0f;
    *rgb = (uint32_t)v[2] & 0xFFFFFFu;
    return 1;
}

static int it_speed(const ItemStack *s, BState state, float *out) {
    JNIEnv *env = fj_get_env();
    int id = 0, meta;
    jfloat f;
    if (!env || !g_items) return 0;
    meta = block_state_to_legacy(state, &id);
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    f = (*env)->CallStaticFloatMethod(env, g_items, m_it_speed, b, id, meta);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    if (fj_check(env, "Items.destroySpeed") || f != f) return 0;   /* NaN: no answer */
    *out = f;
    return 1;
}

static int it_harvest(const ItemStack *s, BState state, int *out) {
    JNIEnv *env = fj_get_env();
    int id = 0, meta;
    jint r;
    if (!env || !g_items) return 0;
    meta = block_state_to_legacy(state, &id);
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_harvest, b, id, meta);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    if (fj_check(env, "Items.canHarvest") || r < 0) return 0;
    *out = r;
    return 1;
}

static int it_limit(const ItemStack *s, int *out) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_items) return 0;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_limit, b);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    if (fj_check(env, "Items.stackLimit") || r <= 0) return 0;
    *out = r;
    return 1;
}

static int it_use_first(const Item *it, Entity *player, World *w, int x, int y, int z, int hand, int face, float hx,
                        float hy, float hz) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_items || !player || !w) return 0;
    mods_lock_forge();
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_use_first, it->mod_handle, player->id, w->dimension,
                                    w->is_remote ? JNI_TRUE : JNI_FALSE, x, y, z, hand, face, hx, hy, hz);
    mods_unlock();
    if (fj_check(env, "Items.useFirst")) return 0;
    return r > 0;
}

static jmethodID m_it_use_info, m_it_use_event;

static int it_use_info(const ItemStack *s, int *action, int *duration) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_items || !m_it_use_info) return 0;
    mods_lock();
    jbyteArray b = stack_bytes(env, s);
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_use_info, b);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    if (fj_check(env, "Items.useInfo") || r < 0) return 0;
    *action = (r >> 24) & 0x7F;
    *duration = r & 0xFFFFFF;
    return 1;
}

static void it_use_event(Entity *player, int hand, int op, int count) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_items || !m_it_use_event || !player || !player->world) return;
    mods_lock();
    (*env)->CallStaticVoidMethod(env, g_items, m_it_use_event, player->id, player->world->dimension,
                                 player->world->is_remote ? JNI_TRUE : JNI_FALSE, hand, op, count);
    fj_check(env, "Items.useEvent");
    mods_unlock();
}

/* A mod item worn: where it goes, whether an armour slot takes it, the modifiers it gives, how it is drawn, and an
 * ISpecialArmor's share of a hit (Items.equipSlot, validArmor, attributes, armorTexture, applyArmor). */
static jmethodID m_it_equip, m_it_valid_armor, m_it_attrs, m_it_armor_tex, m_it_apply_armor;

static int it_equip_slot(const ItemStack *s, int *slot, int *flags) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_items || !m_it_equip) return 0;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_equip, b);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    if (fj_check(env, "Items.equipSlot") || r < 0) return 0;
    *slot = r & 0xFF;
    *flags = (r >> 8) & 0xFF;
    return 1;
}

static int it_valid_armor(const ItemStack *s, int slot, Entity *e, int *ok) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_items || !m_it_valid_armor) return 0;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_valid_armor, b, slot, e ? e->id : -1,
                                    e && e->world ? e->world->dimension : 0,
                                    e && e->world && e->world->is_remote ? JNI_TRUE : JNI_FALSE);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    if (fj_check(env, "Items.validArmor") || r < 0) return 0;
    *ok = r;
    return 1;
}

static int it_attributes(const ItemStack *s, int slot, ItemAttrMod *out, int max) {
    JNIEnv *env = fj_get_env();
    jobjectArray r;
    int n = 0;
    if (!env || !g_items || !m_it_attrs) return -1;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    r = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_items, m_it_attrs, b, slot);
    (*env)->DeleteLocalRef(env, b);
    if (fj_check(env, "Items.attributes") || !r) { mods_unlock(); return -1; }
    jsize k = (*env)->GetArrayLength(env, r);
    for (jsize i = 0; i < k && n < max; i++) {
        /* "name|uuidMost|uuidLeast|amount|operation" */
        char line[160], *p, *q;
        jstring js = (jstring)(*env)->GetObjectArrayElement(env, r, i);
        if (!js) continue;
        jcopy(env, js, line, sizeof line);
        (*env)->DeleteLocalRef(env, js);
        if (!(p = strchr(line, '|'))) continue;
        *p++ = 0;
        ItemAttrMod *m = &out[n];
        snprintf(m->attr, sizeof m->attr, "%s", line);
        m->most = strtoll(p, &q, 10);
        if (*q != '|') continue;
        m->least = strtoll(q + 1, &q, 10);
        if (*q != '|') continue;
        m->amount = strtod(q + 1, &q);
        if (*q != '|') continue;
        m->op = (int)strtol(q + 1, NULL, 10);
        m->is_default = 1;
        n++;
    }
    (*env)->DeleteLocalRef(env, r);
    mods_unlock();
    return n;
}

/* drawn every frame for every piece worn: the answer is kept per stack (item, damage, tag), slot and layer */
#define ARMOR_TEX_CACHE 16
typedef struct { int id, damage, slot, overlay, ok, rgb, flags; uint64_t tag; char path[160]; } ArmorTexEntry;
static SC_THREAD_LOCAL ArmorTexEntry t_armor_tex[ARMOR_TEX_CACHE];
static SC_THREAD_LOCAL int t_armor_tex_next;

static int it_armor_texture(Entity *e, const ItemStack *s, int slot, int overlay, char *path, int len, int *rgb, int *flags) {
    JNIEnv *env = fj_get_env();
    uint64_t tag = s->tag ? nbt_content_hash(s->tag) : 0;
    for (int i = 0; i < ARMOR_TEX_CACHE; i++) {
        const ArmorTexEntry *c = &t_armor_tex[i];
        if (c->id && c->id == s->id && c->damage == s->damage && c->slot == slot && c->overlay == overlay && c->tag == tag) {
            snprintf(path, (size_t)len, "%s", c->path);
            *rgb = c->rgb;
            *flags = c->flags;
            return c->ok;
        }
    }
    if (!env || !g_items || !m_it_armor_tex) return 0;
    ArmorTexEntry *c = &t_armor_tex[t_armor_tex_next];
    t_armor_tex_next = (t_armor_tex_next + 1) % ARMOR_TEX_CACHE;
    memset(c, 0, sizeof *c);
    c->id = s->id; c->damage = s->damage; c->slot = slot; c->overlay = overlay; c->tag = tag; c->rgb = -1;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    jstring r = (jstring)(*env)->CallStaticObjectMethod(env, g_items, m_it_armor_tex, b, slot, overlay ? JNI_TRUE : JNI_FALSE,
                                                        e ? e->id : -1, e && e->world ? e->world->dimension : 0);
    (*env)->DeleteLocalRef(env, b);
    if (!fj_check(env, "Items.armorTexture") && r) {
        /* "loc|rgb|flags" */
        char line[300], *p;
        jcopy(env, r, line, sizeof line);
        if ((p = strchr(line, '|'))) {
            *p++ = 0;
            texture_path(line, c->path, sizeof c->path);
            c->rgb = (int)strtol(p, &p, 10);
            if (*p == '|') c->flags = (int)strtol(p + 1, NULL, 10);
            c->ok = 1;
        }
    }
    if (r) (*env)->DeleteLocalRef(env, r);
    mods_unlock();
    snprintf(path, (size_t)len, "%s", c->path);
    *rgb = c->rgb;
    *flags = c->flags;
    return c->ok;
}

static int it_apply_armor(Entity *e, const char *damage_type, Entity *immediate, Entity *source, int flags, float damage,
                          float *out) {
    JNIEnv *env = fj_get_env();
    jfloat r;
    if (!env || !g_items || !m_it_apply_armor || !e || !e->world) return 0;
    mods_lock_forge();
    jstring t = fj_str(env, damage_type ? damage_type : "generic");
    r = (*env)->CallStaticFloatMethod(env, g_items, m_it_apply_armor, e->id, e->world->dimension,
                                      e->world->is_remote ? JNI_TRUE : JNI_FALSE, t, immediate ? immediate->id : -1,
                                      source ? source->id : -1, flags, damage);
    (*env)->DeleteLocalRef(env, t);
    mods_unlock();
    if (fj_check(env, "Items.applyArmor") || r != r) return 0;
    *out = r;
    return 1;
}

static jmethodID m_it_repairable;

static int it_repairable(const ItemStack *tool, const ItemStack *material, int *ok) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_items || !m_it_repairable) return 0;
    mods_lock_forge();
    jbyteArray a = stack_bytes(env, tool), b = stack_bytes(env, material);
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_repairable, a, b);
    (*env)->DeleteLocalRef(env, a);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    if (fj_check(env, "Items.repairable") || r < 0) return 0;
    *ok = r;
    return 1;
}

/* [fgmisc] Item.getEntityLifespan(stack, world), for the engine's EntityItem constructor */
static jmethodID m_it_lifespan;
static int it_lifespan(const ItemStack *s, World *w, int *out) {
    JNIEnv *env = fj_get_env();
    jint r;
    if (!env || !g_items || !m_it_lifespan) return 0;
    mods_lock_forge();
    jbyteArray a = stack_bytes(env, s);
    r = (*env)->CallStaticIntMethod(env, g_items, m_it_lifespan, a, w ? w->dimension : 0);
    (*env)->DeleteLocalRef(env, a);
    mods_unlock();
    if (fj_check(env, "Items.entityLifespan") || r < 0) return 0;
    *out = r;
    return 1;
}

static const ItemModHooks g_forge_item_hooks = {
    it_name, it_info, it_bar, it_speed, it_harvest, it_limit, it_use_first, it_use_info, it_use_event,
    it_equip_slot, it_valid_armor, it_attributes, it_armor_texture, it_apply_armor, it_repairable, it_lifespan,
};

/* ------------------------------------------------------------------ Forge's recipe book (crafting.h CraftingModHooks)
 * slopcraft.forge.Recipes: CraftingManager over Forge's recipe registry, FurnaceRecipes, the fuel handlers */

static jclass g_recipes;
static jmethodID m_rc_craft, m_rc_smelt, m_rc_xp, m_rc_burn;

static int rc_craft(const ItemStack *grid, int w, int h, ItemStack *out, ItemStack *remaining) {
    JNIEnv *env = fj_get_env();
    jclass bc;
    jobjectArray g, r;
    int ok = 0;
    if (!env || !g_recipes) return 0;
    mods_lock_forge();
    bc = (*env)->FindClass(env, "[B");
    g = bc ? (*env)->NewObjectArray(env, w * h, bc, NULL) : NULL;
    for (int i = 0; g && i < w * h; i++) {
        jbyteArray b = stack_bytes(env, &grid[i]);
        (*env)->SetObjectArrayElement(env, g, i, b);
        (*env)->DeleteLocalRef(env, b);
    }
    r = g ? (jobjectArray)(*env)->CallStaticObjectMethod(env, g_recipes, m_rc_craft, g, w, h, remaining ? JNI_TRUE : JNI_FALSE) : NULL;
    if (!fj_check(env, "Recipes.craft") && r) {
        jbyteArray b = (jbyteArray)(*env)->GetObjectArrayElement(env, r, 0);
        *out = stack_of_bytes(env, b);
        if (b) (*env)->DeleteLocalRef(env, b);
        ok = !stack_empty(out);
        for (int i = 0; ok && remaining && i < w * h && 1 + i < (*env)->GetArrayLength(env, r); i++) {
            b = (jbyteArray)(*env)->GetObjectArrayElement(env, r, 1 + i);
            remaining[i] = stack_of_bytes(env, b);
            if (b) (*env)->DeleteLocalRef(env, b);
        }
    }
    if (r) (*env)->DeleteLocalRef(env, r);
    if (g) (*env)->DeleteLocalRef(env, g);
    if (bc) (*env)->DeleteLocalRef(env, bc);
    mods_unlock();
    return ok;
}

static ItemStack rc_smelt(const ItemStack *in) {
    JNIEnv *env = fj_get_env();
    ItemStack st = stack_make(0, 0, 0);
    jbyteArray r;
    if (!env || !g_recipes) return st;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, in);
    r = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_recipes, m_rc_smelt, b);
    (*env)->DeleteLocalRef(env, b);
    if (!fj_check(env, "Recipes.smelt") && r) st = stack_of_bytes(env, r);
    if (r) (*env)->DeleteLocalRef(env, r);
    mods_unlock();
    return st;
}

static float rc_smelt_xp(const ItemStack *out) {
    JNIEnv *env = fj_get_env();
    jfloat f;
    if (!env || !g_recipes) return -1.0f;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, out);
    f = (*env)->CallStaticFloatMethod(env, g_recipes, m_rc_xp, b);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    return fj_check(env, "Recipes.smeltXp") ? -1.0f : f;
}

static int rc_burn(const ItemStack *s) {
    JNIEnv *env = fj_get_env();
    jint t;
    if (!env || !g_recipes) return -1;
    mods_lock_forge();
    jbyteArray b = stack_bytes(env, s);
    t = (*env)->CallStaticIntMethod(env, g_recipes, m_rc_burn, b);
    (*env)->DeleteLocalRef(env, b);
    mods_unlock();
    return fj_check(env, "Recipes.burnTime") ? -1 : t;
}

static const CraftingModHooks g_forge_crafting_hooks = { rc_craft, rc_smelt, rc_smelt_xp, rc_burn };

static void install_recipes(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Recipes");
    if (!c) { fj_check(env, "finding slopcraft.forge.Recipes"); return; }
    g_recipes = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
#define SM(v, n, s) if (!((v) = (*env)->GetStaticMethodID(env, g_recipes, (n), (s)))) { fj_check(env, "Recipes." n); g_recipes = NULL; return; }
    SM(m_rc_craft, "craft", "([[BIIZ)[[B");
    SM(m_rc_smelt, "smelt", "([B)[B");
    SM(m_rc_xp, "smeltXp", "([B)F");
    SM(m_rc_burn, "burnTime", "([B)I");
#undef SM
    g_crafting_mod_hooks = &g_forge_crafting_hooks;
}

static void install_items(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Items");
    if (!c) { fj_check(env, "finding slopcraft.forge.Items"); return; }
    g_items = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
#define SM(v, n, s) if (!((v) = (*env)->GetStaticMethodID(env, g_items, (n), (s)))) { fj_check(env, "Items." n); g_items = NULL; return; }
    SM(m_it_name, "name", "([B)Ljava/lang/String;");
    SM(m_it_info, "info", "([BZ)[Ljava/lang/String;");
    SM(m_it_bar, "bar", "([B)[I");
    SM(m_it_speed, "destroySpeed", "([BII)F");
    SM(m_it_harvest, "canHarvest", "([BII)I");
    SM(m_it_limit, "stackLimit", "([B)I");
    SM(m_it_use_first, "useFirst", "(IIIZIIIIIFFF)I");
    SM(m_it_use_info, "useInfo", "([B)I");
    SM(m_it_use_event, "useEvent", "(IIZIII)V");
    SM(m_it_equip, "equipSlot", "([B)I");
    SM(m_it_valid_armor, "validArmor", "([BIIIZ)I");
    SM(m_it_attrs, "attributes", "([BI)[Ljava/lang/String;");
    SM(m_it_armor_tex, "armorTexture", "([BIZII)Ljava/lang/String;");
    SM(m_it_apply_armor, "applyArmor", "(IIZLjava/lang/String;IIIF)F");
    SM(m_it_repairable, "repairable", "([B[B)I");
    SM(m_it_lifespan, "entityLifespan", "([BI)I");   /* [fgmisc] */
#undef SM
    g_item_mod_hooks = &g_forge_item_hooks;
}

int forge_bridge_install(JNIEnv *env) {
    jclass nb = (*env)->FindClass(env, "slopcraft/forge/NativeBridge");
    jclass br;
    if (!nb) { (*env)->ExceptionClear(env); log_info("forge: shim without the engine bridge (built without the libraries)"); return 0; }
    if ((*env)->RegisterNatives(env, nb, g_bridge_natives, (jint)(sizeof g_bridge_natives / sizeof g_bridge_natives[0])) != JNI_OK) {
        fj_check(env, "RegisterNatives(NativeBridge)");
        (*env)->DeleteLocalRef(env, nb);
        return 0;
    }
    (*env)->DeleteLocalRef(env, nb);
    gen_yield_install();
    br = (*env)->FindClass(env, "slopcraft/forge/Bridge");
    if (!br) { fj_check(env, "finding slopcraft.forge.Bridge"); return 0; }
    g_bridge = (jclass)(*env)->NewGlobalRef(env, br);
    (*env)->DeleteLocalRef(env, br);
    m_item_use = (*env)->GetStaticMethodID(env, g_bridge, "itemUse", "(IIIZZIIIIIFFF)I");
    m_block_drop = (*env)->GetStaticMethodID(env, g_bridge, "blockDrop", "(IIII)I");
    m_entity_created = (*env)->GetStaticMethodID(env, g_bridge, "entityCreated", "(I)[F");
    m_entity_tick = (*env)->GetStaticMethodID(env, g_bridge, "entityTick", "(IIIZ)V");
    if (!m_item_use || !m_block_drop || !m_entity_created || !m_entity_tick) { fj_check(env, "Bridge methods"); return 0; }
    m_entity_interact = (*env)->GetStaticMethodID(env, g_bridge, "entityInteract", "(IIIII)Z");
    m_entity_attacked = (*env)->GetStaticMethodID(env, g_bridge, "entityAttacked", "(IIIIF)Z");
    if (m_entity_interact && m_entity_attacked) { g_forge_entity_interact_hook = entity_interact; g_mods_entity_attack_hook = entity_attacked; }
    else fj_check(env, "Bridge.entityInteract");
    m_entity_damaged = (*env)->GetStaticMethodID(env, g_bridge, "entityDamaged", "(IIIZLjava/lang/String;IIIF)Z");
    m_entity_fall = (*env)->GetStaticMethodID(env, g_bridge, "entityFall", "(IIIZDZ)F");
    /* [luaevents] the fall and tracking hooks are mods.c's (for both front ends): these are the Forge halves */
    if (m_entity_damaged && m_entity_fall) { g_forge_entity_attack_from_hook = entity_attack_from_java; g_mods_forge_entity_fall = entity_fall_java; }
    else fj_check(env, "Bridge.entityDamaged");
    m_entity_tracked = (*env)->GetStaticMethodID(env, g_bridge, "entityTracked", "(IIIIZ)V");
    if (m_entity_tracked) g_mods_forge_track_changed = entity_tracked;
    else fj_check(env, "Bridge.entityTracked");
    m_bonemeal = (*env)->GetStaticMethodID(env, g_bridge, "bonemeal", "(IZIIIII)I");
    if (m_bonemeal) g_forge_bonemeal_hook = bonemeal_event;
    else fj_check(env, "Bridge.bonemeal");
    m_fill_bucket = (*env)->GetStaticMethodID(env, g_bridge, "fillBucket", "(IZII[BIIIIIDDD)[B");
    if (m_fill_bucket) g_forge_bucket_hook = fill_bucket;
    else fj_check(env, "Bridge.fillBucket");
    m_entity_save = (*env)->GetStaticMethodID(env, g_bridge, "entitySave", "(IIIZ)[B");
    if (m_entity_save) g_mods_entity_save_hook = entity_save;
    else fj_check(env, "Bridge.entitySave");
    g_forge_item_use_hook = item_use;
    g_forge_block_drop_hook = block_drop;
    m_block_drop_chance = (*env)->GetStaticMethodID(env, g_bridge, "blockDropChance", "(IIIIIIFI)I");
    m_block_harvest = (*env)->GetStaticMethodID(env, g_bridge, "blockHarvest", "(IIIIIIIZ)I");
    if (m_block_drop_chance && m_block_harvest) {
        g_forge_block_drop_chance_hook = block_drop_chance;
        g_forge_block_harvest_hook = block_harvest;
    } else {
        fj_check(env, "Bridge.blockHarvest");   /* an older jar: the engine's own drops */
    }
    g_forge_entity_created_hook = entity_created;
    g_forge_entity_tick_hook = entity_tick;
    forge_ext_install(env);
    forge_sim_install(env);
    install_items(env);
    install_recipes(env);
    if (!install_guis(env)) log_warn("forge: the screen bridge is not available; mods' screens will not open");
    log_info("forge: engine bridge installed (%d natives)", (int)(sizeof g_bridge_natives / sizeof g_bridge_natives[0]));
    return 1;
}

/* ------------------------------------------------------------------ the entities a Forge mod's classes simulate */
#include "forge_sim.inc"
