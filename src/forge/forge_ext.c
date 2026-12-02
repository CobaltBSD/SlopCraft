/* forge_ext.c - the engine features the Forge layer shares with the Lua API: named network channels (mods_net.c),
 * the session's player, and (below, as they are added) tile entities, key bindings, rendering hooks and chunk
 * generators. Each block registers its natives on its own Java class (slopcraft.forge.Net, slopcraft.forge.Engine)
 * and sets that class's "wired" flag, so a shim built without the class simply goes without the feature. */
#include "forge_internal.h"
#ifdef _WIN32
#include <windows.h>   /* wglGetProcAddress and the WGL halves of the GL natives */
#else
#include <dlfcn.h>   /* r4: the GLX half of NV_video_capture, where the context is GLX's */
#endif
#include "../mods.h"
#include "../mods_reg.h"   /* luareg: the Lua mods' potions, enchantments, biomes, ... for Registrar */
#include "../net.h"
#include "../options.h"
#include "../render_shader.h"   /* gl_caps / gl_proc_checked */
#include "../render_gl.h"       /* gl_debug_check: SC_GLDEBUG */
#include "../block.h"
#include "../game.h"
#include "../world.h"
#include "../gen.h"
#include "../entity.h"
#include "../entity_internal.h"   /* the attribute instances (forge stubs sweep) */
#include "../player.h"
#include "../model.h"
#include "../server.h"
#include "../server_internal.h"
#include "../gen_biome.h"
#include "../platform.h"
#include "../audio.h"
#include "../render.h"
#include "../stats.h"
#include "../gui.h"
#include "../gui_screens.h"
#include "../textures.h"
#include "../gui_container.h"
#include "../advancements.h"
#include "../item.h"
#include "../crafting.h"
#include "../commands.h"
#include "../tile_tick.h"
#include "../datafix.h"   /* CompoundDataFixer: the mods' fixes and walkers (slopcraft.forge.DataFixers) */

#include "../sound.h"
#include "../maps.h"
#include "../render_mobs.h"   /* the engine's drawing of players and mobs: RenderHooks */
#include "../village.h"
#include "../scoreboard.h"
#include "../advancements.h"
#include "../assets.h"
#include "../textures.h"
#include "../particles.h"
#include "../render_world.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int register_on(JNIEnv *env, const char *cls, const JNINativeMethod *m, int n, jclass *keep) {
    jclass c = (*env)->FindClass(env, cls);
    if (!c) { (*env)->ExceptionClear(env); log_warn("forge: %s is not in the shim; its features are off", cls); return 0; }
    if ((*env)->RegisterNatives(env, c, m, n) != JNI_OK) {
        /* a shim jar older than this binary lacks some natives: the rest still work, one at a time */
        int missing = 0;
        (*env)->ExceptionClear(env);
        for (int i = 0; i < n; i++) {
            if ((*env)->RegisterNatives(env, c, &m[i], 1) == JNI_OK) continue;
            (*env)->ExceptionClear(env);
            if (missing++ < 4) log_warn("forge: %s.%s%s is not in the shim", cls, m[i].name, m[i].signature);
        }
        if (missing == n) { (*env)->DeleteLocalRef(env, c); return 0; }
        log_warn("forge: the shim jar is older than the game (%d native(s) of %s missing): rebuild it (remove build/.forge-java and run make)", missing, cls);
    }
    jfieldID f = (*env)->GetStaticFieldID(env, c, "wired", "Z");
    if (f) (*env)->SetStaticBooleanField(env, c, f, JNI_TRUE);
    else (*env)->ExceptionClear(env);
    if (keep) *keep = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    return 1;
}

#define NM(n, s, f) {(char *)(n), (char *)(s), (void *)(uintptr_t)(void (*)(void))(f)}

/* the integrated server's thread (or the only one): where a server world may load and generate chunks */
static int ext_server_thread(void) { return !g_server.thread || net_thread_is_current(g_server.thread); }
static int ext_client_thread(void) { return !g_server.thread || !net_thread_is_current(g_server.thread); }

/* a World as Java names it: its dimension, and whether it is the client's copy (forge_bridge.c's world_of) */
static World *ext_world_of(int dim, int remote) {
    if (remote) return g_game.world && g_game.world->dimension == dim ? g_game.world : NULL;
    return sv_world(dim);
}

/* ------------------------------------------------------------------ slopcraft.forge.Engine */

static jstring JNICALL n_player_name(JNIEnv *env, jclass c) {
    (void)c;
    return fj_str(env, g_net.username[0] ? g_net.username : "Player");
}

static jstring JNICALL n_player_uuid(JNIEnv *env, jclass c) {
    uint8_t u[16];
    char s[33];
    (void)c;
    sv_offline_uuid(g_net.username[0] ? g_net.username : "Player", u);
    for (int i = 0; i < 16; i++) snprintf(s + i * 2, 3, "%02x", u[i]);
    return fj_str(env, s);
}

static jint JNICALL n_key_register(JNIEnv *env, jclass c, jstring name, jstring cat, jint code) {
    char n[96], k[96];
    (void)c;
    fj_cstr(env, name, n, sizeof n);
    fj_cstr(env, cat, k, sizeof k);
    int h = mods_key_register(n, k, code, "forge");
    if (h < 0) log_warn("forge: no room for key binding %s", n);
    return h;
}
static jboolean JNICALL n_key_down(JNIEnv *env, jclass c, jint h) { (void)env; (void)c; return mods_key_is_down(h) ? JNI_TRUE : JNI_FALSE; }
static jboolean JNICALL n_key_consume(JNIEnv *env, jclass c, jint h) { (void)env; (void)c; return mods_key_consume(h) ? JNI_TRUE : JNI_FALSE; }
static jint JNICALL n_key_code(JNIEnv *env, jclass c, jint h) { (void)env; (void)c; return mods_key_code(h); }
static void JNICALL n_key_set_code(JNIEnv *env, jclass c, jint h, jint code) { (void)env; (void)c; mods_key_set_code(h, code); }
static jstring JNICALL n_key_display(JNIEnv *env, jclass c, jint code) { (void)c; return fj_str(env, key_display_name(code)); }

static jintArray JNICALL n_options(JNIEnv *env, jclass c) {
    const Options *o = &g_options;
    jint v[22] = {
        o->third_person_view, o->hide_gui, o->show_debug_info, o->fancy_graphics, o->render_distance, o->particles,
        o->gui_scale, (jint)(options_fov_degrees(o) * 100.0f), (jint)(o->gamma * 100.0f), (jint)(o->mouse_sensitivity * 100.0f),
        o->bob_view, o->ao, o->render_clouds, o->smooth_camera, o->auto_jump, o->advanced_tooltips, o->invert_mouse,
        o->entity_shadows, o->max_fps, o->mipmap_levels,
        o->fbo_enable, o->use_vbo     /* fgrender: OpenGlHelper.isFramebufferEnabled / useVbo read them */
    };
    (void)c;
    jintArray a = (*env)->NewIntArray(env, 22);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 22, v);
    return a;
}
static jstring JNICALL n_language(JNIEnv *env, jclass c) { (void)c; return fj_str(env, g_options.lang[0] ? g_options.lang : "en_us"); }

/* the client's player: {entity id, dimension}, or null before there is one */
static jintArray JNICALL n_client_player(JNIEnv *env, jclass c) {
    (void)c;
    if (!g_game.world || !g_game.player) return NULL;
    jint v[2] = {g_game.player->e.id, g_game.world->dimension};
    jintArray a = (*env)->NewIntArray(env, 2);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 2, v);
    return a;
}

/* the dimensions the running server has open; null with no server */
static jintArray JNICALL n_server_dims(JNIEnv *env, jclass c) {
    jint v[SV_MAX_WORLDS];
    int n = 0;
    (void)c;
    if (!server_is_running()) return NULL;
    for (int i = 0; i < SV_MAX_WORLDS; i++) if (g_server.worlds[i]) v[n++] = g_server.worlds[i]->dimension;
    jintArray a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, v);
    return a;
}

/* MinecraftServer.getWorld / DimensionManager.initDimension: a dimension nobody is in yet is opened (vanilla keeps
 * the nether and the end loaded from the start; the engine opens them when they are needed) */
static jboolean JNICALL n_open_dim(JNIEnv *env, jclass c, jint dim) {
    (void)env; (void)c;
    if (!server_is_running()) return JNI_FALSE;
    return sv_world_open(dim) ? JNI_TRUE : JNI_FALSE;
}

/* the server's players: entity id and dimension, pairwise */
static jintArray JNICALL n_server_players(JNIEnv *env, jclass c) {
    jint v[SERVER_MAX_PLAYERS * 2];
    int n = 0;
    (void)c;
    if (!server_is_running()) return NULL;
    for (int i = 0; i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p || sp->disconnected) continue;
        v[n++] = sp->p->e.id;
        v[n++] = sp->p->e.dimension;
    }
    jintArray a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, v);
    return a;
}

static jintArray JNICALL n_player_by_name(JNIEnv *env, jclass c, jstring name) {
    char s[64];
    (void)c;
    fj_cstr(env, name, s, sizeof s);
    ServerPlayer *sp = server_is_running() ? sv_player_by_name(s) : NULL;
    if (!sp || !sp->p) return NULL;
    jint v[2] = {sp->p->e.id, sp->p->e.dimension};
    jintArray a = (*env)->NewIntArray(env, 2);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 2, v);
    return a;
}

/* SoundHandler.playSound, on the client's thread (the mixer's other callers are there too) */
static void JNICALL n_play_sound(JNIEnv *env, jclass c, jstring event, jfloat x, jfloat y, jfloat z, jfloat volume,
                                 jfloat pitch, jint category, jboolean ui) {
    char e[160];
    (void)c;
    if (g_server.thread && net_thread_is_current(g_server.thread)) return;   /* the client's thread only */
    fj_cstr(env, event, e, sizeof e);
    if (!e[0]) return;
    if (ui) sound_play_ui(e, pitch);
    else sound_play_at(e, category < 0 || category > 9 ? 0 : category, x, y, z, volume, pitch);
}

/* World.neighborChanged / notifyNeighborsOfStateChange / markBlockRangeForRenderUpdate */
static void JNICALL n_world(JNIEnv *env, jclass c, jint dim, jboolean remote, jint what, jint x, jint y, jint z, jint block,
                            jint x2, jint y2, jint z2, jboolean has2) {
    mods_gen_yield_point();           /* mods.c, A MOD'S WORLDGEN: Underground Biomes' strata go in through here */
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    if (!w) return;
    switch (what) {
    case 0: world_neighbor_changed(w, x, y, z, block_by_id(block), x2, y2, z2); break;
    case 1: world_notify_neighbors(w, x, y, z, block_by_id(block), has2 ? 1 : 0); break;
    case 3: if (!w->is_remote) world_update_comparator_output(w, x, y, z, block_by_id(block)); break;
    case 4: world_check_light(w, x, y, z); break;                                               /* World.checkLight */
    case 5: if (!w->is_remote) world_add_block_event(w, x, y, z, block_by_id(block), x2, y2); break;   /* addBlockEvent */
    case 6:
        /* ExtendedBlockStorage.set on a section of the engine's chunk (slopcraft.forge.EngineSection): block is the
         * state's legacy id; the server's world from its own thread, the client's from the game's */
        if (w->is_remote ? ext_client_thread() : ext_server_thread())
            world_set_state_raw(w, x, y, z, block_state_from_legacy(block >> 4, block & 15));
        break;
    case 7: case 8:
        /* World.setLightFor (7 sky, 8 block; block is the value): the chunk's stored light, and notifyLightSet */
        if (w->is_remote ? ext_client_thread() : ext_server_thread())
            world_set_light_for(w, what == 7 ? LIGHT_SKY : LIGHT_BLOCK, x, y, z, block < 0 ? 0 : block > 15 ? 15 : block);
        break;
    case 9: {
        /* Chunk.generateSkylightMap of a loaded chunk (x, z: the chunk's) - its height map and sky light again */
        Chunk *ch = (w->is_remote ? ext_client_thread() : ext_server_thread()) ? world_get_chunk_if_loaded(w, x, z) : NULL;
        if (ch) { world_generate_sky_light_map(w, ch); ch->is_modified = 1; }
        break;
    }
    case 2:
        /* only the client's world is drawn, and only from the client's thread */
        if (w->is_remote && !(g_server.thread && net_thread_is_current(g_server.thread))) {
            int x0 = x < x2 ? x : x2, y0 = y < y2 ? y : y2, z0 = z < z2 ? z : z2;
            int x1 = x > x2 ? x : x2, y1 = y > y2 ? y : y2, z1 = z > z2 ? z : z2;
            /* a model that follows the tile entity (IndustrialCraft's cable, from its new connections) is resolved
             * again; a large range is only redrawn */
            if ((long)(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) <= 64)
                for (int px = x0; px <= x1; px++)
                    for (int py = y0; py <= y1; py++)
                        for (int pz = z0; pz <= z1; pz++) mods_models_touch(w, px, py, pz);
            chunks_mark_dirty(x0, y0, z0, x1, y1, z1);
        }
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ the world and its entities, for the Java views
 * (net.minecraft.world.World, Entity, EntityLivingBase, EntityPlayer): what vanilla's code does to them, done by the
 * engine's own code */

static Entity *ext_entity(World *w, int id) { return w && id >= 0 ? world_entity_by_id(w, id) : NULL; }

/* World.getEntitiesWithinAABB: the ids of the entities whose boxes touch the box (all of them, but except) */
static jintArray JNICALL n_entities_in(JNIEnv *env, jclass c, jint dim, jboolean remote, jint except, jdouble x0,
                                       jdouble y0, jdouble z0, jdouble x1, jdouble y1, jdouble z1) {
    World *w = ext_world_of(dim, remote);
    Entity *out[1024];
    jint ids[1024];
    int n;
    AABB box;
    (void)c;
    if (!w) return (*env)->NewIntArray(env, 0);
    box.minX = x0; box.minY = y0; box.minZ = z0; box.maxX = x1; box.maxY = y1; box.maxZ = z1;
    n = world_entities_in_aabb(w, ext_entity(w, except), box, NULL, NULL, out, 1024);
    for (int i = 0; i < n; i++) ids[i] = out[i]->id;
    jintArray a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, ids);
    return a;
}

/* World.playSound (a sound event's name; except: the player who hears it already) */
static void JNICALL n_sound(JNIEnv *env, jclass c, jint dim, jboolean remote, jint except, jdouble x, jdouble y,
                            jdouble z, jstring name, jint category, jfloat volume, jfloat pitch) {
    World *w = ext_world_of(dim, remote);
    char s[160];
    (void)c;
    if (!w) return;
    fj_cstr(env, name, s, sizeof s);
    if (!strncmp(s, "minecraft:", 10)) memmove(s, s + 10, strlen(s + 10) + 1);
    if (s[0]) world_play_sound(w, ext_entity(w, except), x, y, z, s, category, volume, pitch);
}

/* World.playEvent */
static void JNICALL n_event(JNIEnv *env, jclass c, jint dim, jboolean remote, jint except, jint type, jint x, jint y,
                            jint z, jint data) {
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    if (w) world_play_event(w, ext_entity(w, except), type, x, y, z, data);
}

/* WorldServer.spawnParticle(type, longDistance, x, y, z, count, dx, dy, dz, speed, args) and its EntityPlayerMP form
 * (player >= 0): one SPacketParticles to each player in reach, or to that player (entity.c, server_send.c) */
static void JNICALL n_server_particles(JNIEnv *env, jclass c, jint dim, jint type, jboolean long_distance, jdouble x,
                                       jdouble y, jdouble z, jint count, jdouble dx, jdouble dy, jdouble dz, jdouble speed,
                                       jint param, jint player) {
    World *w = ext_world_of(dim, 0);
    (void)env; (void)c;
    if (!w || w->is_remote) return;
    Entity *only = player >= 0 ? ext_entity(w, player) : NULL;
    if (player >= 0 && !only) return;
    world_server_particles_ex(w, only, type, long_distance ? 1 : 0, x, y, z, count, dx, dy, dz, speed, param);
}

/* World.spawnParticle on the client's world (the server's spawns none, as vanilla's) */
static void JNICALL n_particle(JNIEnv *env, jclass c, jint dim, jboolean remote, jint type, jdouble x, jdouble y,
                               jdouble z, jdouble vx, jdouble vy, jdouble vz, jint param) {
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    if (!w || !w->is_remote || (g_server.thread && net_thread_is_current(g_server.thread))) return;
    particles_spawn(w, type, x, y, z, vx, vy, vz, param);
}

/* World.spawnEntity of an EntityItem: the stack at a place, with its motion and pickup delay; the new entity's id */
static jint JNICALL n_spawn_item(JNIEnv *env, jclass c, jint dim, jboolean remote, jdouble x, jdouble y, jdouble z,
                                 jbyteArray stack, jdouble mx, jdouble my, jdouble mz, jint delay) {
    World *w = ext_world_of(dim, remote);
    ItemStack st;
    Entity *e;
    jsize n = stack ? (*env)->GetArrayLength(env, stack) : 0;
    (void)c;
    if (!w || w->is_remote || n <= 0) return -1;
    uint8_t *data = xmalloc((size_t)n);
    (*env)->GetByteArrayRegion(env, stack, 0, n, (jbyte *)data);
    Nbt *t = nbt_parse(data, (size_t)n);
    free(data);
    if (!t) return -1;
    st = stack_from_nbt(t);
    nbt_free(t);
    if (stack_empty(&st)) { stack_free(&st); return -1; }
    e = entity_spawn_item(w, x, y, z, st);
    if (!e) return -1;
    e->motionX = mx; e->motionY = my; e->motionZ = mz;
    e->pickupDelay = delay;
    return e->id;
}

/* World.spawnEntity of an EntityXPOrb */
static jint JNICALL n_spawn_xp(JNIEnv *env, jclass c, jint dim, jdouble x, jdouble y, jdouble z, jint value) {
    World *w = ext_world_of(dim, 0);
    Entity *e;
    (void)env; (void)c;
    if (!w || value <= 0) return -1;
    e = entity_spawn_xp_orb(w, x, y, z, value);
    return e ? e->id : -1;
}

/* World.addWeatherEffect of an EntityLightningBolt: the engine's bolt (effect only: no fire, no damage) */
static jint JNICALL n_lightning(JNIEnv *env, jclass c, jint dim, jdouble x, jdouble y, jdouble z, jboolean effect_only) {
    World *w = ext_world_of(dim, 0);
    Entity *e;
    (void)env; (void)c;
    if (!w) return -1;
    e = world_spawn_lightning(w, x, y, z, effect_only ? 1 : 0);
    return e ? e->id : -1;
}

/* Entity.setFire (seconds > 0) / extinguish (<= 0) */
static void JNICALL n_fire(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint seconds) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    (void)env; (void)c;
    if (!e) return;
    if (seconds > 0) entity_set_fire(e, seconds);
    else entity_extinguish(e);
}

/* EntityLivingBase potions: op 0 add (duration, amplifier, ambient, particles), 1 remove, 2 ask -> {active,
 * amplifier, duration} */
static jintArray JNICALL n_potion(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint op, jint potion,
                                  jint duration, jint amplifier, jboolean ambient, jboolean particles) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    jint v[3] = {0, 0, 0};
    (void)c;
    if (e && potion >= 0) {
        if (op == 0) entity_add_potion(e, potion, duration, amplifier, ambient ? 1 : 0, particles ? 1 : 0);
        else if (op == 1) entity_remove_potion(e, potion);
        else {
            int amp = entity_potion_amplifier(e, potion);
            if (amp >= 0) { v[0] = 1; v[1] = amp; v[2] = entity_potion_duration(e, potion); }
        }
    }
    jintArray a = (*env)->NewIntArray(env, 3);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 3, v);
    return a;
}

/* light and heights: what 0 World.getLight(pos) (skylight subtracted), 1 the sky's stored light, 2 the blocks',
 * 3 canSeeSky, 4 getHeight(x, z), 5 getPrecipitationHeight, 6 World.getLightFromNeighbors, 7 World.getSeaLevel,
 * 8 the non-empty sections of the chunk at (x, z) */
static jint JNICALL n_light(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint y, jint z, jint what) {
    mods_gen_yield_point();
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    if (!w) return what == 4 || what == 5 ? 64 : what == 7 ? 63 : 0;
    switch (what) {
    case 0: return world_get_light(w, x, y, z, 0);
    case 1: return world_get_light_for(w, LIGHT_SKY, x, y, z);
    case 2: return world_get_light_for(w, LIGHT_BLOCK, x, y, z);
    case 3: return world_can_see_sky(w, x, y, z);
    case 4: return world_get_height(w, x, z);
    case 5:
        /* World.getPrecipitationHeight reads getChunk(pos), which on the server loads or generates the chunk */
        if (!remote && ext_server_thread() && !world_chunk_generating(w, x >> 4, z >> 4)) world_get_chunk(w, x >> 4, z >> 4);
        return world_get_precipitation_height(w, x, z);
    /* the server's world has the generator's (a client's World keeps vanilla's default) */
    case 7: return remote ? 63 : gen_sea_level(w->generator);
    case 9: return !remote && server_all_players_asleep(w);   /* WorldServer.areAllPlayersAsleep */
    case 8: {
        /* Chunk.isEmptyBetween: a bit per section that holds a block; WorldServer.getChunk loads or generates the
         * chunk, a client's World answers its EmptyChunk (no sections) for one it does not have */
        Chunk *ch = !remote && ext_server_thread() && !world_chunk_generating(w, x >> 4, z >> 4)
                    ? world_get_chunk(w, x >> 4, z >> 4) : world_get_chunk_if_loaded(w, x >> 4, z >> 4);
        int mask = 0;
        for (int i = 0; ch && i < CHUNK_SECTIONS; i++)
            if (ch->sections[i] && ch->sections[i]->block_ref_count > 0) mask |= 1 << i;
        return mask;
    }
    default:
        /* World.getCombinedLight(pos, lightValue): the sky and block light from the neighbours, packed as the light map's
         * coordinates (sky << 20 | block << 4), the block light at least lightValue (what - 16) */
        if (what >= 16 && what < 32) return world_get_combined_light(w, x, y, z, what - 16);
        return world_get_light(w, x, y, z, 1);
    }
}

/* Chunk.getBlockStorageArray of the engine's chunk (cx, cz): its blocks as legacy ids (id << 4 | meta), the sections
 * one after another, each indexed (y << 8) | (z << 4) | x as vanilla's are, and a section with no block in it all 0
 * (null in Java, as vanilla's array has an empty section). The server's world loads or generates the chunk, as
 * WorldServer.getChunk does; a chunk that is not there is null. */
static jcharArray JNICALL n_chunk_blocks(JNIEnv *env, jclass c, jint dim, jboolean remote, jint cx, jint cz) {
    mods_gen_yield_point();
    World *w = ext_world_of(dim, remote);
    Chunk *ch;
    jcharArray a;
    (void)c;
    if (!w) return NULL;
    ch = !remote && ext_server_thread() && !world_chunk_generating(w, cx, cz) ? world_get_chunk(w, cx, cz)
                                                                              : world_get_chunk_if_loaded(w, cx, cz);
    if (!ch) return NULL;
    a = (*env)->NewCharArray(env, CHUNK_SECTIONS * 4096);
    if (!a) return NULL;
    for (int i = 0; i < CHUNK_SECTIONS; i++) {
        ChunkSection *s = ch->sections[i];
        if (s && s->block_ref_count > 0) (*env)->SetCharArrayRegion(env, a, i * 4096, 4096, (const jchar *)s->blocks);
    }
    return a;
}

/* EntityPlayer.sendPlayerAbilities: the abilities a mod set, onto the engine's player (and to its client) */
static void JNICALL n_set_abilities(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint flags) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    Player *p = e && e->kind == ENT_PLAYER ? e->player : NULL;
    (void)env; (void)c;
    if (!p) return;
    p->is_flying = (flags & 1) != 0;
    p->allow_flying = (flags & 2) != 0;
    p->disable_damage = (flags & 4) != 0;
    p->allow_edit = (flags & 8) != 0;
    if (!remote) { ServerPlayer *sp = sv_player_of(e); if (sp) sv_send_abilities(sp); }
}

/* FoodStats: op 0 addExhaustion(a), 1 addStats(food a, saturation modifier b); -> {food, saturation} */
static jfloatArray JNICALL n_food(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint op, jfloat a, jfloat b) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    Player *p = e && e->kind == ENT_PLAYER ? e->player : NULL;
    jfloat v[2] = {20.0f, 5.0f};
    (void)c;
    if (p) {
        if (op == 0) player_add_exhaustion(p, a);
        else if (op == 1) {
            int food = (int)a;
            p->food.food_level = p->food.food_level + food > 20 ? 20 : p->food.food_level + food;
            float sat = p->food.saturation + (float)food * b * 2.0f;
            p->food.saturation = sat > (float)p->food.food_level ? (float)p->food.food_level : sat;
        }
        v[0] = (jfloat)p->food.food_level;
        v[1] = p->food.saturation;
    }
    jfloatArray r = (*env)->NewFloatArray(env, 2);
    if (r) (*env)->SetFloatArrayRegion(env, r, 0, 2, v);
    return r;
}

/* InventoryPlayer.addItemStackToInventory: what did not fit (as the stack's count left) */
static jint JNICALL n_give(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jbyteArray stack) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    Player *p = e && e->kind == ENT_PLAYER ? e->player : NULL;
    ItemStack st;
    jsize n = stack ? (*env)->GetArrayLength(env, stack) : 0;
    int left;
    (void)c;
    if (!p || n <= 0) return -1;
    uint8_t *data = xmalloc((size_t)n);
    (*env)->GetByteArrayRegion(env, stack, 0, n, (jbyte *)data);
    Nbt *t = nbt_parse(data, (size_t)n);
    free(data);
    if (!t) return -1;
    st = stack_from_nbt(t);
    nbt_free(t);
    player_inv_add_stack(p, &st);
    left = stack_empty(&st) ? 0 : st.count;
    stack_free(&st);
    return left;
}

/* World.destroyBlock */
static jboolean JNICALL n_destroy(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint y, jint z, jboolean drop) {
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    return w && world_destroy_block(w, x, y, z, drop ? 1 : 0) ? JNI_TRUE : JNI_FALSE;
}

/* World.scheduleUpdate / scheduleBlockUpdate */
static void JNICALL n_schedule(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint y, jint z, jint block,
                               jint delay, jint priority) {
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    if (w && !w->is_remote) world_schedule_update(w, x, y, z, block_by_id(block), delay, priority);
}

/* World.rayTraceBlocks: {type (0 miss, 1 block), x, y, z, face, hit x, y, z} */
static jdoubleArray JNICALL n_ray(JNIEnv *env, jclass c, jint dim, jboolean remote, jdouble x0, jdouble y0, jdouble z0,
                                  jdouble x1, jdouble y1, jdouble z1, jboolean liquids, jboolean ignore_no_box) {
    World *w = ext_world_of(dim, remote);
    jdouble v[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    (void)c;
    if (w) {
        Vec3d a = {x0, y0, z0}, b = {x1, y1, z1};
        RayHit h = world_ray_trace(w, a, b, liquids ? 1 : 0, ignore_no_box ? 1 : 0, 0);
        if (h.type == HIT_BLOCK) {
            v[0] = 1; v[1] = h.x; v[2] = h.y; v[3] = h.z; v[4] = (jdouble)h.face;
            v[5] = h.hit.x; v[6] = h.hit.y; v[7] = h.hit.z;
        }
    }
    jdoubleArray r = (*env)->NewDoubleArray(env, 8);
    if (r) (*env)->SetDoubleArrayRegion(env, r, 0, 8, v);
    return r;
}

/* World.getDifficulty: 0 peaceful .. 3 hard */
static jint JNICALL n_difficulty(JNIEnv *env, jclass c, jint dim, jboolean remote) {
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    return w ? w->info.difficulty : 2;
}

/* GameRules.getString: the world's rule (the overworld's, for a dimension that shares them), or null */
static jstring JNICALL n_game_rule(JNIEnv *env, jclass c, jint dim, jboolean remote, jstring name) {
    World *w = ext_world_of(dim, remote);
    char k[96];
    const char *v;
    (void)c;
    if (!w) return NULL;
    fj_cstr(env, name, k, sizeof k);
    if (w->derived_from) w = w->derived_from;
    v = w->info.game_rules ? nbt_string(w->info.game_rules, k, NULL) : NULL;
    return v ? (*env)->NewStringUTF(env, v) : NULL;
}

/* A vanilla tile entity of the server's world (a chest, a mob spawner) as a mod reads it (World.getTileEntity:
 * slopcraft.forge.Tiles.vanilla): its record, made for the block when it has none yet; empty: no tile entity. */
static jbyteArray JNICALL n_vanilla_tile(JNIEnv *env, jclass c, jint dim, jint x, jint y, jint z) {
    World *w = ext_world_of(dim, 0);
    Nbt *t;
    size_t len = 0;
    uint8_t *data;
    jbyteArray a;
    (void)c;
    if (!w || y < 0 || y > 255 || !(t = tile_get_or_create(w, x, y, z))) return (*env)->NewByteArray(env, 0);
    data = nbt_serialize(t, &len);
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

/* ... and what the mod's code made of it (TileEntity.writeToNBT) back into the record: TileEntity.readFromNBT, as
 * /blockdata replaces it (the id and the position stay the record's) */
static void JNICALL n_vanilla_tile_set(JNIEnv *env, jclass c, jint dim, jint x, jint y, jint z, jbyteArray bytes) {
    World *w = ext_world_of(dim, 0);
    Nbt *te, *src;
    jsize n;
    uint8_t *data;
    char id[96];
    (void)c;
    if (!w || !bytes || (n = (*env)->GetArrayLength(env, bytes)) <= 0) return;
    data = xmalloc((size_t)n);
    (*env)->GetByteArrayRegion(env, bytes, 0, n, (jbyte *)data);
    src = nbt_parse(data, (size_t)n);
    free(data);
    if (!src) return;
    if (!(te = tile_get_or_create(w, x, y, z))) {
        /* a chunk still being populated (the generator's neighbours are not loaded chunks yet): the record goes
         * where the engine's own generators put theirs */
        if (nbt_string(src, "id", NULL)) gw_set_tile_nbt(w, x, y, z, src);
        nbt_free(src);
        return;
    }
    snprintf(id, sizeof id, "%s", nbt_string(te, "id", ""));
    for (int i = 0; i < te->count; i++) nbt_free(te->children[i]);
    free(te->children);
    te->children = NULL;
    te->count = 0;
    for (int i = 0; i < src->count; i++) {
        Nbt *ch = nbt_clone(src->children[i]);
        free(ch->name);
        ch->name = xstrdup(src->children[i]->name ? src->children[i]->name : "");
        nbt_add(te, ch);
    }
    nbt_free(src);
    if (id[0]) nbt_set_string(te, "id", id);
    nbt_set_int(te, TAG_INT, "x", x);
    nbt_set_int(te, TAG_INT, "y", y);
    nbt_set_int(te, TAG_INT, "z", z);
    Chunk *ch = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (ch) ch->is_modified = 1;
}

/* A vanilla container's slots, live (slopcraft.forge.Tiles.LiveSlots): the TileEntityChest, TileEntityFurnace,
 * TileEntityHopper ... a mod gets from World.getTileEntity keep their items in the engine's record, so what an
 * IndustrialCraft machine pushes into a chest (its IItemHandler capability, or IInventory) is there at once for the
 * engine's hoppers, comparators and open windows, and what they did is what the mod reads. A slot crosses as the
 * record's "Items" entry (ItemStack.writeToNBT plus "Slot"); empty: nothing in it. */
static const Nbt *container_entry(const Nbt *t, int slot) {
    const Nbt *items = t ? nbt_get(t, "Items") : NULL;
    for (int i = 0; items && items->type == TAG_LIST && i < items->count; i++)
        if ((int)(nbt_int(items->children[i], "Slot", -1) & 255) == slot) return items->children[i];
    return NULL;
}

static jbyteArray JNICALL n_container_slot(JNIEnv *env, jclass c, jint dim, jint x, jint y, jint z, jint slot) {
    World *w = ext_world_of(dim, 0);
    const Nbt *e = w && y >= 0 && y < 256 ? container_entry(tile_get(w, x, y, z), slot) : NULL;
    size_t len = 0;
    uint8_t *data;
    jbyteArray a;
    (void)c;
    if (!e) return (*env)->NewByteArray(env, 0);
    data = nbt_serialize(e, &len);
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

/* IInventory.setInventorySlotContents on the record: the entry replaced (kept in slot order, as
 * ItemStackHelper.saveAllItems writes them), the chunk dirty and the comparators told (TileEntity.markDirty) */
static void JNICALL n_container_set_slot(JNIEnv *env, jclass c, jint dim, jint x, jint y, jint z, jint slot, jbyteArray bytes) {
    World *w = ext_world_of(dim, 0);
    Nbt *t, *items, *src = NULL;
    jsize n = bytes ? (*env)->GetArrayLength(env, bytes) : 0;
    ItemStack st = stack_make(0, 0, 0);
    (void)c;
    if (!w || y < 0 || y > 255 || slot < 0 || slot > 255 || !(t = tile_get(w, x, y, z))) return;
    if (n > 0) {
        uint8_t *data = xmalloc((size_t)n);
        (*env)->GetByteArrayRegion(env, bytes, 0, n, (jbyte *)data);
        src = nbt_parse(data, (size_t)n);
        free(data);
        if (src) st = stack_from_nbt(src);
        nbt_free(src);
    }
    items = (Nbt *)nbt_get(t, "Items");
    if (!items || items->type != TAG_LIST) {
        items = nbt_add(t, nbt_list("Items", TAG_COMPOUND));
    }
    for (int i = 0; i < items->count; i++) {
        if ((int)(nbt_int(items->children[i], "Slot", -1) & 255) != slot) continue;
        nbt_free(items->children[i]);
        memmove(items->children + i, items->children + i + 1, sizeof(Nbt *) * (size_t)(items->count - i - 1));
        items->count--;
        i--;
    }
    int at = items->count;
    for (int i = 0; i < items->count; i++)
        if ((int)(nbt_int(items->children[i], "Slot", -1) & 255) > slot) { at = i; break; }
    if (!stack_empty(&st)) {
        Nbt *e = stack_to_nbt(&st, NULL);
        Nbt *sb = nbt_new(TAG_BYTE, "Slot");
        sb->v.i = (int8_t)slot;
        e->children = xrealloc(e->children, sizeof(Nbt *) * (size_t)(e->count + 1));
        memmove(e->children + 1, e->children, sizeof(Nbt *) * (size_t)e->count);
        e->children[0] = sb;
        e->count++;
        nbt_add(items, e);   /* at the end, then moved to its place */
        if (at < items->count - 1) {
            memmove(items->children + at + 1, items->children + at, sizeof(Nbt *) * (size_t)(items->count - 1 - at));
            items->children[at] = e;
        }
    }
    stack_free(&st);
    Chunk *ch = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (ch) ch->is_modified = 1;
    BState s = world_get_state(w, x, y, z);
    if (BS_ID(s) != 0) world_update_comparator_output(w, x, y, z, bs_block(s));
}

/* TileEntityLockableLoot.fillWithLoot(null), the engine's, before a mod's view of the container is made from the
 * record: the view then holds no loot table of its own to roll */
static void JNICALL n_container_fill_loot(JNIEnv *env, jclass c, jint dim, jint x, jint y, jint z) {
    World *w = ext_world_of(dim, 0);
    (void)env; (void)c;
    if (w && y >= 0 && y < 256) tile_fill_loot(w, x, y, z, NULL);
}

/* an EntityItem view: {the stack as NBT} of the engine's item entity */
static jbyteArray JNICALL n_item_entity(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    jbyteArray a;
    size_t len = 0;
    uint8_t *data;
    (void)c;
    if (!e || e->kind != ENT_ITEM || stack_empty(&e->item)) return (*env)->NewByteArray(env, 0);
    Nbt *t = stack_to_nbt(&e->item, "");
    data = nbt_serialize(t, &len);
    nbt_free(t);
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

/* EntityItem.setItem / setPickupDelay on a view: stack (null: keep it; empty: the entity goes), delay (< -1: keep) */
static void JNICALL n_item_entity_set(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jbyteArray stack,
                                      jint delay) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    (void)c;
    if (!e || e->kind != ENT_ITEM) return;
    if (delay >= -1) e->pickupDelay = delay;
    if (!stack) return;
    jsize n = (*env)->GetArrayLength(env, stack);
    ItemStack st = stack_make(0, 0, 0);
    if (n > 0) {
        uint8_t *data = xmalloc((size_t)n);
        (*env)->GetByteArrayRegion(env, stack, 0, n, (jbyte *)data);
        Nbt *t = nbt_parse(data, (size_t)n);
        free(data);
        if (t) { st = stack_from_nbt(t); nbt_free(t); }
    }
    stack_free(&e->item);
    e->item = st;
    if (stack_empty(&e->item)) e->isDead = 1;
}

/* the client world's entities of a mod's own kind, for Draw's entity pass: {id, Java class handle} pairs */
static jintArray JNICALL n_java_entities(JNIEnv *env, jclass c) {
    World *w = g_game.world;
    int n = 0, cap = 64;
    jint *v;
    jintArray a;
    (void)c;
    if (!w) return (*env)->NewIntArray(env, 0);
    v = xmalloc(sizeof *v * (size_t)cap);
    for (int i = 0; i < world_entity_count(w); i++) {
        Entity *e = world_entity_at(w, i);
        const ModEntityDef *d;
        if (!e || e->isDead || !e->type) continue;
        if (!(d = mods_entity_def_by_id(e->type->legacy_id)) || d->java <= 0) continue;
        if (!(e->type->flags & ETF_JAVA) && !d->java_render) continue;
        if (n + 2 > cap) { cap *= 2; v = xrealloc(v, sizeof *v * (size_t)cap); }
        v[n++] = e->id;
        v[n++] = d->java;
    }
    a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, v);
    free(v);
    return a;
}

/* paulscode's SoundSystem as a mod drives it (slopcraft.forge.client.EngineSoundSystem): a file played, stopped,
 * moved, asked after */
static jint JNICALL n_sound_file(JNIEnv *env, jclass c, jstring ns, jstring path, jint category, jfloat x, jfloat y,
                                 jfloat z, jfloat volume, jfloat pitch, jboolean attenuate, jboolean loop) {
    char n[64], p[200];
    (void)c;
    fj_cstr(env, ns, n, sizeof n);
    fj_cstr(env, path, p, sizeof p);
    return (jint)sound_play_file(n, p, category, x, y, z, volume, pitch, attenuate ? 1 : 0, loop ? 1 : 0);
}

/* SoundEventAccessor.cloneEntry: "name|volume|pitch|stream", or null */
static jstring JNICALL n_sound_pick(JNIEnv *env, jclass c, jstring event) {
    char e[160], name[200], out[260];
    float v = 1.0f, p = 1.0f;
    int st = 0;
    (void)c;
    fj_cstr(env, event, e, sizeof e);
    if (!sound_pick_file(e, name, sizeof name, &v, &p, &st)) return NULL;
    snprintf(out, sizeof out, "%s|%g|%g|%d", name, (double)v, (double)p, st);
    return (*env)->NewStringUTF(env, out);
}

static void JNICALL n_sound_stop(JNIEnv *env, jclass c, jint handle) {
    (void)env; (void)c;
    sound_stop_handle((uint32_t)handle);
}

static void JNICALL n_sound_update(JNIEnv *env, jclass c, jint handle, jfloat x, jfloat y, jfloat z, jfloat volume, jfloat pitch) {
    (void)env; (void)c;
    sound_update_handle((uint32_t)handle, x, y, z, volume, pitch);
}

static jboolean JNICALL n_sound_playing(JNIEnv *env, jclass c, jint handle) {
    (void)env; (void)c;
    return sound_is_playing((uint32_t)handle) ? JNI_TRUE : JNI_FALSE;
}

/* GuiScreen.getClipboardString / setClipboardString: the system clipboard (set: the text, or null to read it) */
static jstring JNICALL n_clipboard(JNIEnv *env, jclass c, jstring set) {
    (void)c;
    if (set) {
        const char *s = (*env)->GetStringUTFChars(env, set, NULL);
        if (s) { plat_clipboard_set(s); (*env)->ReleaseStringUTFChars(env, set, s); }
        return NULL;
    }
    const char *t = plat_clipboard_get();
    return (*env)->NewStringUTF(env, t ? t : "");
}

/* ---- the server's villages (src/village.c), as a mod's VillageCollection and Village views read them ---------- */

/* a village's state: {id, center x y z, radius, villagers, golems, tick, last door added, no-breed tick, door count}, then
 * per door {x, y, z, inside facing, last activity, opening restriction, detached} (Village's and VillageDoorInfo's) */
static jintArray village_array(JNIEnv *env, const Village *v) {
    int n = 11 + 7 * v->door_count;
    jint *a = malloc(sizeof(jint) * (size_t)n);
    jintArray out;
    if (!a) return NULL;
    a[0] = v->id; a[1] = v->cx; a[2] = v->cy; a[3] = v->cz; a[4] = v->radius; a[5] = v->num_villagers;
    a[6] = v->num_golems; a[7] = v->tick; a[8] = v->last_add; a[9] = v->no_breed_ticks; a[10] = v->door_count;
    for (int i = 0; i < v->door_count; i++) {
        const VillageDoor *d = v->doors[i];
        jint *o = a + 11 + 7 * i;
        o[0] = d->x; o[1] = d->y; o[2] = d->z; o[3] = (jint)d->inside; o[4] = d->last_activity; o[5] = d->restriction;
        o[6] = d->detached;
    }
    out = (*env)->NewIntArray(env, n);
    if (out) (*env)->SetIntArrayRegion(env, out, 0, n, a);
    free(a);
    return out;
}

/* VillageCollection.getNearestVillage (id 0) or the village of that id; null: none */
static jintArray JNICALL n_village(JNIEnv *env, jclass c, jint dim, jint x, jint y, jint z, jint radius, jint id) {
    World *w = ext_world_of(dim, 0);
    Village *v;
    (void)c;
    if (!w) return NULL;
    v = id ? village_by_id(w, id) : village_nearest(w, x, y, z, radius);
    return v ? village_array(env, v) : NULL;
}

/* VillageCollection.getVillageList: the ids of the world's villages */
static jintArray JNICALL n_village_ids(JNIEnv *env, jclass c, jint dim) {
    World *w = ext_world_of(dim, 0);
    jint ids[512];
    int n = 0;
    Village *v;
    jintArray a;
    (void)c;
    while (w && n < 512 && (v = village_at(w, n)) != NULL) { ids[n] = v->id; n++; }
    a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, ids);
    return a;
}

/* Village's members that change the engine's village: op 0 a player's reputation (by UUID; an online player of that
 * UUID is matched as the engine matches one, by name for an old entry), 1 modifyPlayerReputation(delta), 2
 * setDefaultPlayerReputation(delta), 3 addOrRenewAgressor(entity), 4 findNearestVillageAggressor(entity) -> id or -1,
 * 5 getNearestTargetPlayer(entity) -> id or -1, 6 endMatingSeason, 7 VillageCollection.addToVillagerPositionList
 * at (most, least, delta) as x y z */
static jint JNICALL n_village_op(JNIEnv *env, jclass c, jint dim, jint id, jint op, jint entity, jlong most, jlong least, jint delta) {
    World *w = ext_world_of(dim, 0);
    Village *v = w && op != 7 ? village_by_id(w, id) : NULL;
    Entity *e = ext_entity(w, entity), *r;
    (void)env; (void)c;
    if (op == 7) { if (w) village_add_villager_position(w, (int)most, (int)least, delta); return 0; }
    if (!v) return op == 4 || op == 5 ? -1 : 0;
    switch (op) {
    case 0:
        for (int i = 0; w && i < world_entity_count(w); i++) {
            Entity *p = world_entity_at(w, i);
            if (p->kind == ENT_PLAYER && p->uuid_most == most && p->uuid_least == least) return village_reputation(v, p);
        }
        for (int i = 0; i < v->rep_count; i++)
            if (v->reps[i].has_uuid && v->reps[i].most == most && v->reps[i].least == least) return v->reps[i].s;
        return 0;
    case 1:
        for (int i = 0; w && i < world_entity_count(w); i++) {
            Entity *p = world_entity_at(w, i);
            if (p->kind == ENT_PLAYER && p->uuid_most == most && p->uuid_least == least) return village_modify_reputation(v, p, delta);
        }
        return village_modify_reputation_uuid(v, most, least, delta);
    case 2: village_set_default_reputation(v, delta); return 0;
    case 3: if (e) village_add_aggressor(v, e); return 0;
    case 4: r = e ? village_nearest_aggressor(v, e) : NULL; return r ? r->id : -1;
    case 5: r = e ? village_nearest_target_player(v, e) : NULL; return r ? r->id : -1;
    case 6: village_end_mating_season(v); return 0;
    default: return 0;
    }
}

/* NetHandlerPlayClient.getPlayerInfoMap: the client's tab list (SPacketPlayerListItem), "uuid hex\tname\tgame mode\t
 * ping\tdisplay name" each */
static jobjectArray JNICALL n_player_list(JNIEnv *env, jclass c) {
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray out = (*env)->NewObjectArray(env, g_net.player_count, sc, NULL);
    (void)c;
    for (int i = 0; out && i < g_net.player_count; i++) {
        const NetPlayerInfo *pi = &g_net.players[i];
        char line[400], hex[33];
        for (int k = 0; k < 16; k++) snprintf(hex + 2 * k, 3, "%02x", pi->uuid[k]);
        snprintf(line, sizeof line, "%s\t%s\t%d\t%d\t%s", hex, pi->name, pi->game_mode, pi->ping, pi->display);
        jstring s = fj_str(env, line);
        (*env)->SetObjectArrayElement(env, out, i, s);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    return out;
}

/* ---- Forge's villager professions (slopcraft.forge.Villagers; src/mobs_passive2.c VillagerModHooks) ----------- */

typedef struct { char name[96], skin[160], zombie[160]; char careers[16][48]; int career_count, used; } ModProfession;
static ModProfession *g_profs;
static int g_prof_count;
static jclass g_villagers_cls;
static jmethodID m_villager_trades;

/* a ResourceLocation "mod:textures/x.png" in the mod layer's path form ("textures/mod/x.png", render_mobs.c) */
static void skin_path(const char *rl, char *out, size_t n) {
    const char *colon = strchr(rl, ':'), *path = colon ? colon + 1 : rl, *slash = strchr(path, '/');
    if (colon && slash && strncmp(rl, "minecraft:", 10) != 0)
        snprintf(out, n, "%.*s/%.*s/%s", (int)(slash - path), path, (int)(colon - rl), rl, slash + 1);
    else snprintf(out, n, "%s", path);
}

static int vh_profession_count(void) { return g_prof_count > 6 ? g_prof_count : 6; }
static int vh_career_count(int prof) { return prof >= 0 && prof < g_prof_count && g_profs[prof].used ? g_profs[prof].career_count : 0; }
static const char *vh_career_name(int prof, int career) {
    if (prof < 0 || prof >= g_prof_count || !g_profs[prof].used || g_profs[prof].career_count <= 0) return NULL;
    /* VillagerProfession.getCareer: an id past the last is the first */
    if (career < 1 || career > g_profs[prof].career_count) career = 1;
    return g_profs[prof].careers[career - 1];
}
static const char *vh_skin(int prof) { return prof >= 6 && prof < g_prof_count && g_profs[prof].used ? g_profs[prof].skin : NULL; }
static const char *vh_zombie_skin(int prof) { return prof >= 6 && prof < g_prof_count && g_profs[prof].used ? g_profs[prof].zombie : NULL; }
static const char *vh_profession_name(int prof) { return prof >= 0 && prof < g_prof_count && g_profs[prof].used ? g_profs[prof].name : NULL; }
static int vh_profession_id(const char *name) {
    for (int i = 0; name && i < g_prof_count; i++) if (g_profs[i].used && !strcmp(g_profs[i].name, name)) return i;
    return -1;
}

static void vh_trades(Entity *e, int prof, int career, int level) {
    JNIEnv *env = fj_get_env();
    jlong seed;
    if (!env || !g_villagers_cls || !m_villager_trades || !e || !e->world) return;
    mods_lock();
    seed = (*env)->CallStaticLongMethod(env, g_villagers_cls, m_villager_trades, (jint)e->world->dimension, (jint)e->id,
                                        (jint)prof, (jint)career, (jint)level, (jlong)e->rand.seed);
    if (!fj_check(env, "Villagers.trades")) e->rand.seed = seed;
    mods_unlock();
}

static const VillagerModHooks VILLAGER_HOOKS = {
    .profession_count = vh_profession_count, .career_count = vh_career_count, .trades = vh_trades,
    .career_name = vh_career_name, .skin = vh_skin, .zombie_skin = vh_zombie_skin,
    .profession_name = vh_profession_name, .profession_id = vh_profession_id,
};

/* Villagers.push: "id\tregistry name\tskin\tzombie skin\tcareer,career,..." per profession */
static void JNICALL n_villager_professions(JNIEnv *env, jclass c, jobjectArray rows) {
    jsize n = rows ? (*env)->GetArrayLength(env, rows) : 0;
    (void)c;
    for (jsize i = 0; i < n; i++) {
        jstring js = (jstring)(*env)->GetObjectArrayElement(env, rows, i);
        char *row = js ? fj_cstr_dup(env, js) : NULL;
        if (js) (*env)->DeleteLocalRef(env, js);
        if (!row) continue;
        char *f[5] = {0};
        int k = 0;
        for (char *p = row; k < 5; k++) { f[k] = p; p = strchr(p, '\t'); if (!p) { k++; break; } *p++ = 0; }
        int id = atoi(f[0]);
        if (k == 5 && id >= 0 && id < 4096) {
            if (id >= g_prof_count) {
                g_profs = xrealloc(g_profs, sizeof(ModProfession) * (size_t)(id + 1));
                memset(g_profs + g_prof_count, 0, sizeof(ModProfession) * (size_t)(id + 1 - g_prof_count));
                g_prof_count = id + 1;
            }
            ModProfession *mp = &g_profs[id];
            memset(mp, 0, sizeof *mp);
            mp->used = 1;
            snprintf(mp->name, sizeof mp->name, "%s", f[1]);
            skin_path(f[2], mp->skin, sizeof mp->skin);
            skin_path(f[3], mp->zombie, sizeof mp->zombie);
            for (char *p = f[4]; p && *p && mp->career_count < 16;) {
                char *comma = strchr(p, ',');
                snprintf(mp->careers[mp->career_count++], sizeof mp->careers[0], "%.*s", comma ? (int)(comma - p) : (int)strlen(p), p);
                p = comma ? comma + 1 : NULL;
            }
        }
        free(row);
    }
    villager_set_forge_hooks(g_prof_count > 0 ? &VILLAGER_HOOKS : NULL);   /* beside the Lua mods' (mods_reg.c) */
}

/* a trade Villagers.trades made: onto the server's villager */
static ItemStack stack_of_bytes(JNIEnv *env, jbyteArray a) {
    ItemStack st = {0};
    Nbt *t = a && (*env)->GetArrayLength(env, a) > 0 ? fj_nbt_from_java(env, a) : NULL;
    if (t) { st = stack_from_nbt(t); nbt_free(t); }
    return st;
}
static void JNICALL n_villager_trade(JNIEnv *env, jclass c, jint dim, jint id, jbyteArray b1, jbyteArray b2, jbyteArray sell,
                                     jint uses, jint max_uses, jboolean reward) {
    World *w = ext_world_of(dim, 0);
    Entity *e = ext_entity(w, id);
    (void)c;
    if (!e) return;
    villager_add_trade(e, stack_of_bytes(env, b1), stack_of_bytes(env, b2), stack_of_bytes(env, sell), uses, max_uses, reward);
}

/* ---- the engine's GL, as LWJGL's GLContext reports it to a mod (slopcraft.forge.client.GLInfo) ------------------ */

/* GL_VENDOR, GL_RENDERER, GL_VERSION, GL_EXTENSIONS of the engine's context: asked of the driver on the game's thread
 * (the context is current there) the first time, kept for every thread after */
static char *g_gl_strings[4];
static void gl_strings_load(void) {
    static const GLenum names[4] = {GL_VENDOR, GL_RENDERER, GL_VERSION, GL_EXTENSIONS};
    if (g_gl_strings[2] || !ext_client_thread()) return;
    for (int i = 0; i < 4; i++) {
        const char *s = (const char *)glGetString(names[i]);
        if (i == 2 && !s) return;                          /* no context yet */
        g_gl_strings[i] = xstrdup(s ? s : "");
    }
}

static jobjectArray JNICALL n_gl_strings(JNIEnv *env, jclass c) {
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray out;
    (void)c;
    gl_strings_load();
    if (!g_gl_strings[2] || !sc) return NULL;
    out = (*env)->NewObjectArray(env, 4, sc, NULL);
    for (int i = 0; out && i < 4; i++) {
        jstring s = fj_str(env, g_gl_strings[i]);
        (*env)->SetObjectArrayElement(env, out, i, s);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    return out;
}

/* Draw.nGetFloat: glGetFloatv of the engine's GL state as it stands, on the game's thread (16 values; null elsewhere) */
static jfloatArray JNICALL n_get_float(JNIEnv *env, jclass c, jint pname) {
    GLfloat v[16] = {0};
    jfloatArray a;
    (void)c;
    if (!ext_client_thread() || !g_gl_strings[2]) return NULL;
    glGetFloatv((GLenum)pname, v);
    a = (*env)->NewFloatArray(env, 16);
    if (a) (*env)->SetFloatArrayRegion(env, a, 0, 16, v);
    return a;
}

/* ---- the scoreboard, as a mod's Scoreboard sees it (net.minecraft.scoreboard.Scoreboard, java/full) ---------------
 * remote 0: the integrated server's (scoreboard.c), which a mod reads and changes; remote 1: the client's copy, which
 * the server's packets keep (g_net), read only. Rows are tab separated:
 *   op 0 objectives    name, criteria, display name, render type (0 integer, 1 hearts)
 *   op 1 scores        entry, objective, value, locked (of entry a, or of every entry when a is NULL)
 *   op 2 teams         name, display name, prefix, suffix, colour ordinal, flags (1 friendly fire, 2 see friendly
 *                      invisibles), name tag visibility, death message visibility, collision rule, then the members
 *   op 3 display slots slot, objective
 * and the changes (the server's only; the answer is {"1"} or {"0"}):
 *   10 add objective a with criteria b   11 remove objective a          12 objective a's display name b
 *   13 objective a's render type v       14 display slot v shows a (NULL: nothing)
 *   20 score of entry a in objective b = v                             22 reset entry a's score in b (NULL: every)
 *   23 lock (v 1) or unlock entry a's score in b
 *   30 create team a   31 remove team a   32 entry a joins team b   33 entry a leaves its team   34 a leaves team b
 *   35 team a's info b: display, prefix, suffix, colour, flags, name tag visibility, death messages, collision */
static jobjectArray sb_rows(JNIEnv *env, char **rows, int n) {
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray out = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
    for (int i = 0; out && i < n; i++) {
        jstring js = fj_str(env, rows[i]);
        (*env)->SetObjectArrayElement(env, out, i, js);
        if (js) (*env)->DeleteLocalRef(env, js);
    }
    for (int i = 0; i < n; i++) free(rows[i]);
    free(rows);
    return out;
}

static void sb_row_add(char ***rows, int *n, int *cap, const char *text) {
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 16; *rows = xrealloc(*rows, sizeof(char *) * (size_t)*cap); }
    (*rows)[(*n)++] = xstrdup(text);
}

static jobjectArray sb_answer(JNIEnv *env, int ok) {
    char **rows = NULL;
    int n = 0, cap = 0;
    sb_row_add(&rows, &n, &cap, ok ? "1" : "0");
    return sb_rows(env, rows, n);
}

static jobjectArray JNICALL n_sb(JNIEnv *env, jclass c, jint op, jboolean remote, jstring ja, jstring jb, jint v) {
    char a[512], b[1024], line[4096];
    const char *pa = ja ? fj_cstr(env, ja, a, sizeof a) : NULL, *pb = jb ? fj_cstr(env, jb, b, sizeof b) : NULL;
    char **rows = NULL;
    int n = 0, cap = 0;
    (void)c;
    if (remote) {
        /* the client's copy (net.h) */
        if (op == 0) {
            for (int i = 0; i < g_net.objective_cap; i++) {   /* [items] the mirror grows */
                const NetObjective *o = &g_net.objectives[i];
                if (!o->used) continue;
                snprintf(line, sizeof line, "%s\tdummy\t%s\t%d", o->name, o->display, o->render_type);
                sb_row_add(&rows, &n, &cap, line);
            }
        } else if (op == 1) {
            for (int i = 0; i < g_net.score_cap; i++) {
                const NetScore *sc = &g_net.scores[i];
                if (!sc->used || (pa && strcmp(sc->entry, pa))) continue;
                snprintf(line, sizeof line, "%s\t%s\t%d\t0", sc->entry, sc->objective, sc->value);
                sb_row_add(&rows, &n, &cap, line);
            }
        } else if (op == 2) {
            for (int i = 0; i < g_net.team_cap; i++) {
                const NetTeam *t = &g_net.teams[i];
                if (!t->used) continue;
                int k = snprintf(line, sizeof line, "%s\t%s\t%s\t%s\t%d\t%d\t%s\talways\t%s", t->name, t->display, t->prefix,
                                 t->suffix, t->color, t->friendly_flags, t->visibility, t->collision);
                for (int m = 0; m < t->member_count && k > 0 && k < (int)sizeof line - 2; m++)
                    k += snprintf(line + k, sizeof line - (size_t)k, "\t%s", t->members[m]);
                sb_row_add(&rows, &n, &cap, line);
            }
        } else if (op == 3) {
            for (int i = 0; i < NET_DISPLAY_SLOTS; i++) {
                if (!g_net.display_slot[i][0]) continue;
                snprintf(line, sizeof line, "%d\t%s", i, g_net.display_slot[i]);
                sb_row_add(&rows, &n, &cap, line);
            }
        } else return NULL;
        return sb_rows(env, rows, n);
    }
    if (!sb_active()) return op < 10 ? sb_rows(env, rows, 0) : sb_answer(env, 0);
    switch (op) {
    case 0: {
        SbObjective *os[512];
        int k = sb_objectives(os, 512);
        for (int i = 0; i < k; i++) {
            snprintf(line, sizeof line, "%s\t%s\t%s\t%d", os[i]->name, sb_criteria_name(os[i]->criteria),
                     os[i]->display ? os[i]->display : os[i]->name, os[i]->render);
            sb_row_add(&rows, &n, &cap, line);
        }
        return sb_rows(env, rows, n);
    }
    case 1: {
        const char *entries[4096];
        int ne = pa ? 1 : sb_entries(entries, 4096);
        if (pa) entries[0] = pa;
        for (int i = 0; i < ne; i++) {
            SbScore *sc[512];
            int k = sb_entry_scores(entries[i], sc, 512);
            for (int j = 0; j < k; j++) {
                snprintf(line, sizeof line, "%s\t%s\t%d\t%d", entries[i], sc[j]->obj->name, sc[j]->value, sc[j]->locked);
                sb_row_add(&rows, &n, &cap, line);
            }
        }
        return sb_rows(env, rows, n);
    }
    case 2: {
        SbTeam *ts[512];
        int k = sb_teams(ts, 512);
        for (int i = 0; i < k; i++) {
            SbTeam *t = ts[i];
            int len = snprintf(line, sizeof line, "%s\t%s\t%s\t%s\t%d\t%d\t%s\t%s\t%s", t->name, t->display ? t->display : t->name,
                               t->prefix ? t->prefix : "", t->suffix ? t->suffix : "", t->color,
                               (t->friendly_fire ? 1 : 0) | (t->see_invisibles ? 2 : 0), sb_visibility_name(t->nametag),
                               sb_visibility_name(t->death_messages), sb_collision_name(t->collision));
            const char *members[1024];
            int m = sb_team_members(t, members, 1024);
            for (int j = 0; j < m && len > 0 && len < (int)sizeof line - 2; j++)
                len += snprintf(line + len, sizeof line - (size_t)len, "\t%s", members[j]);
            sb_row_add(&rows, &n, &cap, line);
        }
        return sb_rows(env, rows, n);
    }
    case 3:
        for (int i = 0; i < SB_SLOTS; i++) {
            SbObjective *o = sb_display_slot(i);
            if (!o) continue;
            snprintf(line, sizeof line, "%d\t%s", i, o->name);
            sb_row_add(&rows, &n, &cap, line);
        }
        return sb_rows(env, rows, n);
    case 10: {
        int crit = pb ? sb_criteria_find(pb) : -1;
        return sb_answer(env, pa && crit >= 0 && sb_add_objective(pa, crit) != NULL);
    }
    case 11: { SbObjective *o = pa ? sb_objective(pa) : NULL; if (o) sb_remove_objective(o); return sb_answer(env, o != NULL); }
    case 12: { SbObjective *o = pa ? sb_objective(pa) : NULL; if (o && pb) sb_objective_set_display(o, pb); return sb_answer(env, o != NULL); }
    case 13: { SbObjective *o = pa ? sb_objective(pa) : NULL; if (o) sb_objective_set_render(o, v); return sb_answer(env, o != NULL); }
    case 14: { SbObjective *o = pa ? sb_objective(pa) : NULL; if (v >= 0 && v < SB_SLOTS) sb_set_display_slot(v, o); return sb_answer(env, 1); }
    case 20: case 23: {
        SbObjective *o = pb ? sb_objective(pb) : NULL;
        SbScore *sc = o && pa ? sb_score(pa, o) : NULL;
        if (sc && op == 20) sb_score_set(sc, v);
        if (sc && op == 23) sc->locked = v != 0;
        return sb_answer(env, sc != NULL);
    }
    case 22: { SbObjective *o = pb ? sb_objective(pb) : NULL; if (pa) sb_reset_scores(pa, o); return sb_answer(env, pa != NULL); }
    case 30: return sb_answer(env, pa && sb_create_team(pa) != NULL);
    case 31: { SbTeam *t = pa ? sb_team(pa) : NULL; if (t) sb_remove_team(t); return sb_answer(env, t != NULL); }
    case 32: return sb_answer(env, pa && pb && sb_join_team(pa, pb));
    case 33: return sb_answer(env, pa && sb_leave_teams(pa));
    case 34: { SbTeam *t = pb ? sb_team(pb) : NULL; if (t && pa) sb_leave_team(pa, t); return sb_answer(env, t != NULL); }
    case 35: {
        SbTeam *t = pa ? sb_team(pa) : NULL;
        char *f[8] = {0};
        int k = 0;
        if (!t || !pb) return sb_answer(env, 0);
        snprintf(line, sizeof line, "%s", pb);
        for (char *p = line; p && k < 8; k++) { f[k] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
        if (k < 8) return sb_answer(env, 0);
        free(t->display); t->display = xstrdup(f[0]);
        free(t->prefix); t->prefix = xstrdup(f[1]);
        free(t->suffix); t->suffix = xstrdup(f[2]);
        t->color = atoi(f[3]);
        t->friendly_fire = (atoi(f[4]) & 1) != 0;
        t->see_invisibles = (atoi(f[4]) & 2) != 0;
        if (sb_visibility_by_name(f[5]) >= 0) t->nametag = sb_visibility_by_name(f[5]);
        if (sb_visibility_by_name(f[6]) >= 0) t->death_messages = sb_visibility_by_name(f[6]);
        if (sb_collision_by_name(f[7]) >= 0) t->collision = sb_collision_by_name(f[7]);
        sb_team_changed(t);
        return sb_answer(env, 1);
    }
    default: return NULL;
    }
}

/* EntityItem.onCollideWithPlayer: the engine's pickup (player.c), on the server's item and player */
static void JNICALL n_item_pickup(JNIEnv *env, jclass c, jint dim, jint item, jint player) {
    World *w = ext_world_of(dim, 0);
    Entity *it = ext_entity(w, item), *p = ext_entity(w, player);
    (void)env; (void)c;
    if (it && p && p->kind == ENT_PLAYER && p->player && it->kind == ENT_ITEM) player_try_pickup(p->player, it);
}

/* ---- the server's command manager, as a mod's ServerCommandManager sees it ------------------------------------- */

/* ICommandManager.executeCommand of a mod: the line run by the engine's dispatcher in that server world as the sender -
 * a player (with its permission), another entity or a position (id -1: a block, the server, a function's
 * CommandSenderWrapper: level 2); the number of successful runs */
static jint JNICALL n_run_command(JNIEnv *env, jclass c, jint dim, jint id, jdouble x, jdouble y, jdouble z, jstring line, jboolean feedback) {
    World *w = ext_world_of(dim, 0);
    char *l = fj_cstr_dup(env, line);
    int r = 0;
    (void)c;
    if (w && l) {
        Entity *e = ext_entity(w, id);
        /* a player runs it as the player (single player's owner: op level 4), anything else as a wrapper (level 2) */
        r = commands_execute_in(&g_game, w, e, e ? e->posX : x, e ? e->posY : y, e ? e->posZ : z, l[0] == '/' ? l + 1 : l,
                                e && e->kind == ENT_PLAYER ? -1 : 2, feedback);
    }
    free(l);
    return r;
}

/* ServerCommandManager.getCommands: "name\talias\talias" per command */
static jobjectArray JNICALL n_command_names(JNIEnv *env, jclass c) {
    const char *names[256], *a1[256], *a2[256];
    int n = commands_names(names, a1, a2, 256);
    char **rows = NULL, line[256];
    int k = 0, cap = 0;
    (void)c;
    for (int i = 0; i < n; i++) {
        snprintf(line, sizeof line, "%s\t%s\t%s", names[i], a1[i] ? a1[i] : "", a2[i] ? a2[i] : "");
        sb_row_add(&rows, &k, &cap, line);
    }
    return sb_rows(env, rows, k);
}

/* LanguageManager.getLanguages: the game's languages - vanilla's (the asset index's pack.mcmeta) and the active
 * resource packs' (LanguageMetadataSection) - "code\tname\tregion\tbidirectional" each */
/* vanilla's own languages, from its pack.mcmeta in the asset index (rows "code\tname\tregion\tbidi") */
static void vanilla_languages(char ***rows, int *n, int *cap) {
    char line[256];
    size_t len;
    uint8_t *txt = assets_load_index_object("pack.mcmeta", &len);
    JVal *j = txt ? json_parse((const char *)txt) : NULL;
    JVal *l = j ? json_get(j, "language") : NULL;
    free(txt);
    for (int i = 0; l && l->type == J_OBJ && i < l->count; i++) {
        if (!l->items[i] || l->items[i]->type != J_OBJ) continue;
        snprintf(line, sizeof line, "%s\t%s\t%s\t%d", l->keys[i], json_str(l->items[i], "name", ""),
                 json_str(l->items[i], "region", ""), json_bool(l->items[i], "bidirectional", 0));
        sb_row_add(rows, n, cap, line);
    }
    json_free(j);
}

/* The index does not change while the game runs, so its languages are read once, by forge_ext_install before a
 * second thread can ask (and read only afterwards). LanguageManager.getCurrentLanguage asks for the whole list, and
 * mods ask for that often - from the server's thread too, where reading and parsing the file on every call came to
 * several per cent of a Twilight Forest tick. Vanilla's LanguageManager builds its map once per resource reload. */
static char **g_vanilla_langs;
static int g_vanilla_lang_count = -1, g_vanilla_lang_cap;

static jobjectArray JNICALL n_languages(JNIEnv *env, jclass c) {
    char **rows = NULL, line[256];
    int n = 0, cap = 0;
    (void)c;
    if (g_vanilla_lang_count < 0) vanilla_languages(&rows, &n, &cap);   /* the index was not there to read at install */
    else for (int i = 0; i < g_vanilla_lang_count; i++) sb_row_add(&rows, &n, &cap, g_vanilla_langs[i]);
    for (int p = 0; p < assets_active_pack_count(); p++) {
        const AssetPack *pk = assets_active_pack_at(p);
        for (int i = 0; i < pk->language_count; i++) {
            snprintf(line, sizeof line, "%s\t%s\t%s\t%d", pk->languages[i].code, pk->languages[i].name, pk->languages[i].region,
                     pk->languages[i].bidirectional);
            sb_row_add(&rows, &n, &cap, line);
        }
    }
    return sb_rows(env, rows, n);
}

/* the client's state a mod reads of Minecraft: {Locale.isUnicode, Minecraft.isUnicode, Minecraft.getDebugFPS,
 * ambient occlusion level, the client's tick count (GuiIngame.getUpdateCounter), the open-to-LAN flag} */
static jintArray JNICALL n_client_flags(JNIEnv *env, jclass c) {
    jint v[9];
    jintArray a;
    (void)c;
    v[0] = i18n_is_unicode();
    v[1] = gui_is_unicode();
    v[2] = g_game.fps;
    v[3] = g_options.ao;
    v[4] = (jint)g_game.ticks;
    v[5] = g_server.running && g_server.port > 0;   /* shared to LAN: the server listens */
    v[6] = g_game.in_game_has_focus;                 /* Minecraft.inGameHasFocus */
    v[7] = g_game.focused;                           /* Display.isActive */
    v[8] = game_is_demo();                           /* Minecraft.isDemo */
    a = (*env)->NewIntArray(env, 9);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 9, v);
    return a;
}

/* Minecraft.setIngameNotInFocus (and setIngameFocus's grab): the engine's mouse let go or grabbed */
static void JNICALL n_ingame_focus(JNIEnv *env, jclass c, jboolean on) {
    (void)env; (void)c;
    if (ext_client_thread()) game_set_ingame_focus(&g_game, on != 0);
}

/* Chunk.getInhabitedTime: the engine's chunk's (0 for one not loaded) */
static jlong JNICALL n_chunk_inhabited(JNIEnv *env, jclass c, jint dim, jboolean remote, jint cx, jint cz) {
    World *w = ext_world_of(dim, remote);
    Chunk *ch = w ? world_get_chunk_if_loaded(w, cx, cz) : NULL;
    (void)env; (void)c;
    return ch ? (jlong)ch->inhabited_time : 0;
}

/* GuiNewChat (Minecraft.ingameGUI.getChatGUI()): op 0 print json (id: printChatMessageWithOptionalDeletion's line id,
 * 0 none), 1 addToSentMessages(text), 2 clearChatMessages(sent = id), 3 resetScroll, 4 deleteChatLine(id); the
 * answer of 5 getSentMessages and 6 {getChatOpen, getLineCount} */
static jobjectArray JNICALL n_chat_gui(JNIEnv *env, jclass c, jint op, jstring text, jint id) {
    char *t = text ? fj_cstr_dup(env, text) : NULL;
    char **rows = NULL, line[64];
    int n = 0, cap = 0;
    (void)c;
    switch (op) {
    case 0: {
        NetTextEvent ev[16];
        int ne = 0;
        char *f = t ? net_text_format_events(t, ev, 16, &ne) : NULL;
        if (f) {
            chat_add_events(f, ev, ne);   /* r4: its click and hover spans, as a server's chat line's are kept */
            if (id) game_chat_id(&g_game, id, f); else game_chat(&g_game, "%s", f);
            free(f);
        }
        break;
    }
    case 1: gui_chat_add_sent(t); break;
    case 2: gui_chat_clear(&g_game, id != 0); break;
    case 3: chat_reset_scroll(); break;
    case 4: {
        int k = 0;
        for (int i = 0; i < g_game.chat_count; i++) if (g_game.chat[i].id != id) g_game.chat[k++] = g_game.chat[i];
        g_game.chat_count = k;
        break;
    }
    case 5: {
        const char **sent;
        int m = gui_chat_sent(&sent);
        for (int i = 0; i < m; i++) sb_row_add(&rows, &n, &cap, sent[i]);
        free(t);
        return sb_rows(env, rows, n);
    }
    case 6:
        snprintf(line, sizeof line, "%d\t%d", g_game.screen && gui_screen_is_chat(g_game.screen), g_game.chat_count);
        sb_row_add(&rows, &n, &cap, line);
        free(t);
        return sb_rows(env, rows, n);
    case 7: {   /* r4: drawnChatLines, newest first: "updateCounter id json" each */
        static char json[16384], row[16448];
        int created, lid;
        for (int k = 0; hud_chat_drawn_line(k, &created, &lid, json, sizeof json); k++) {
            snprintf(row, sizeof row, "%d\t%d\t%s", created, lid, json);
            sb_row_add(&rows, &n, &cap, row);
        }
        free(t);
        return sb_rows(env, rows, n);
    }
    case 8: {   /* r4: the version of the lines, scrollPos and isScrolled */
        int scrolled = 0, pos = hud_chat_scroll_state(&scrolled);
        snprintf(line, sizeof line, "%u\t%d\t%d", hud_chat_version(), pos, scrolled);
        sb_row_add(&rows, &n, &cap, line);
        free(t);
        return sb_rows(env, rows, n);
    }
    case 9: {   /* r4: chatLines, oldest first: "updateCounter id json" each */
        static char json[16384], row[16448];
        for (int i = 0; hud_chat_message_json(&g_game, i, json, sizeof json); i++) {
            snprintf(row, sizeof row, "%d\t%d\t%s", g_game.chat[i].created_tick, g_game.chat[i].id, json);
            sb_row_add(&rows, &n, &cap, row);
        }
        free(t);
        return sb_rows(env, rows, n);
    }
    default: break;
    }
    free(t);
    return NULL;
}

/* ForgeChunkManager's forced chunk (slopcraft.forge.ChunkLoading): the server world keeps it, and loads it now when
 * forced on the server's thread (elsewhere its next tick's random-tick pass meets it loaded or the player brings it) */
static void JNICALL n_force_chunk(JNIEnv *env, jclass c, jint dim, jint cx, jint cz, jboolean on) {
    World *w = ext_world_of(dim, 0);
    (void)env; (void)c;
    if (!w) return;
    world_force_chunk(w, cx, cz, on);
    if (on && ext_server_thread() && !world_chunk_generating(w, cx, cz)) world_get_chunk(w, cx, cz);
}

/* ForgeChunkManager.saveWorld wrote forcedchunks.dat from the layer's tickets alone (on vanilla's file IO thread, the
 * caller here): the Lua mods' tickets go back into it (mods.h g_mods_forced_merge_hook) */
static void JNICALL n_forced_merge(JNIEnv *env, jclass c, jint dim) {
    World *w = ext_world_of(dim, 0);
    (void)env; (void)c;
    if (w && g_mods_forced_merge_hook) g_mods_forced_merge_hook(w);
}

/* DynamicTexture / TextureUtil.uploadTexture: a mod's pixels (ARGB ints, as BufferedImage gives them) as the texture of
 * that name ("minecraft:dynamic/x_1" or a mod's "ns:path"), on the game's thread (where the GL context is) */
static void JNICALL n_dynamic_texture(JNIEnv *env, jclass c, jstring name, jint w, jint h, jintArray argb) {
    char n[256], path[320];
    jsize len = argb ? (*env)->GetArrayLength(env, argb) : 0;
    (void)c;
    if (!ext_client_thread() || w <= 0 || h <= 0 || len < (jsize)w * h || (size_t)w * (size_t)h > 16u * 1024 * 1024) return;
    fj_cstr(env, name, n, sizeof n);
    const char *colon = strchr(n, ':');
    if (!colon || !strncmp(n, "minecraft:", 10)) snprintf(path, sizeof path, "%s", colon ? colon + 1 : n);
    else {
        const char *p = colon + 1, *slash = strchr(p, '/');
        if (slash) snprintf(path, sizeof path, "%.*s/%.*s/%s", (int)(slash - p), p, (int)(colon - n), n, slash + 1);
        else snprintf(path, sizeof path, "%s", p);
    }
    jint *px = (*env)->GetIntArrayElements(env, argb, NULL);
    if (!px) return;
    uint8_t *rgba = xmalloc((size_t)w * (size_t)h * 4);
    for (int i = 0; i < w * h; i++) {
        uint32_t v = (uint32_t)px[i];
        rgba[i * 4] = (uint8_t)(v >> 16); rgba[i * 4 + 1] = (uint8_t)(v >> 8); rgba[i * 4 + 2] = (uint8_t)v; rgba[i * 4 + 3] = (uint8_t)(v >> 24);
    }
    (*env)->ReleaseIntArrayElements(env, argb, px, JNI_ABORT);
    tex_set_pixels(path, rgba, w, h);
    free(rgba);
}

/* GuiIngame.setOverlayMessage: the action bar line of the client's HUD (animate: vanilla's cycling colour) */
static void JNICALL n_overlay_message(JNIEnv *env, jclass c, jstring text, jboolean animate) {
    char *t = fj_cstr_dup(env, text);
    (void)c;
    hud_set_overlay_message(&g_game, t ? t : "", animate != 0);
    free(t);
}

/* World.getBiome: the biome id at a column. On the server it is World.getBiomeForCoordsBody: the chunk's own array
 * when the chunk is loaded, else the generator's BiomeProvider (not plains), without loading anything (gw_biome) */
static jint JNICALL n_biome(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint z) {
    mods_gen_yield_point();
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    if (!w) return 1;
    return !remote && w->generator && ext_server_thread() ? gw_biome_any(w, x, z) : world_get_biome(w, x, z);
}

/* EntityPlayer.addExperience */
static void JNICALL n_xp(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint amount) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    (void)env; (void)c;
    if (e && e->kind == ENT_PLAYER && e->player && !remote) player_add_experience(e->player, amount);
}

/* a player's PlayerCapabilities: {creative, flying, allowFlying, invulnerable, allowEdit, flySpeed, walkSpeed} */
static jfloatArray JNICALL n_abilities(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    World *w = ext_world_of(dim, remote);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    Player *p = e && e->kind == ENT_PLAYER ? e->player : NULL;
    jfloat v[11];
    jfloatArray a;
    (void)c;
    if (!p) return NULL;
    v[0] = (jfloat)p->is_creative; v[1] = (jfloat)p->is_flying; v[2] = (jfloat)p->allow_flying;
    v[3] = (jfloat)p->disable_damage; v[4] = (jfloat)p->allow_edit; v[5] = p->fly_speed; v[6] = p->walk_speed;
    v[7] = (jfloat)p->xp_level; v[8] = p->xp; v[9] = (jfloat)p->xp_total;   /* experienceLevel, experience, experienceTotal */
    v[10] = (jfloat)p->game_type;                                            /* PlayerInteractionManager.getGameType */
    a = (*env)->NewFloatArray(env, 11);
    if (a) (*env)->SetFloatArrayRegion(env, a, 0, 11, v);
    return a;
}

/* EntityPlayer.addExperienceLevel (EntityPlayer.onEnchant takes levels this way) */
static void JNICALL n_xp_level(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint levels) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    Player *p = e && e->kind == ENT_PLAYER ? e->player : NULL;
    (void)env; (void)c;
    if (!p || remote) return;
    p->xp_level += levels;
    if (p->xp_level < 0) { p->xp_level = 0; p->xp = 0.0f; p->xp_total = 0; }
}

/* an entity's keyed state, as the renderer and the tracker read it ("sheep.color"): get, or set when set != 0 */
static jint JNICALL n_entity_int(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring key, jboolean set, jint value) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    char k[64];
    (void)c;
    if (!e) return 0;
    fj_cstr(env, key, k, sizeof k);
    double out;
    if (forge_sim_prop(e, k, set, value, &out)) return (jint)out;
    if (set) return entity_set_int(e, k, value);
    return entity_get_int(e, k, 0);
}

static jfloat JNICALL n_entity_float(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring key, jboolean set, jfloat value) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    char k[64];
    (void)c;
    if (!e) return 0.0f;
    fj_cstr(env, key, k, sizeof k);
    double out;
    if (forge_sim_prop(e, k, set, value, &out)) return (jfloat)out;
    if (set) return (jfloat)entity_set_float(e, k, value);
    return entity_get_float(e, k, 0.0f);
}

/* RenderGlobal.loadRenderers: every chunk of the world being drawn built again (F3+A), on the game thread */
static void JNICALL n_reload_renderers(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    if (!g_game.world || (g_server.thread && net_thread_is_current(g_server.thread))) return;
    chunks_settings_changed(&(RenderSettings){g_options.render_distance, g_options.ao, g_options.fancy_graphics,
                                              g_options.mipmap_levels, 1});
}

/* StatisticsManager.readStat on the client: the table SPacketStatistics fills */
static jint JNICALL n_client_stat(JNIEnv *env, jclass c, jstring name) {
    char n[160];
    (void)c;
    return stat_get(fj_cstr(env, name, n, sizeof n));
}

static void JNICALL n_lang_inject(JNIEnv *env, jclass c, jstring key, jstring value) {
    char k[256], v[1024];
    (void)c;
    mods_lang_inject(fj_cstr(env, key, k, sizeof k), fj_cstr(env, value, v, sizeof v));
}

/* ---- the engine's own screens and vanilla's classes for them (slopcraft.forge.Guis) */
extern const ScreenClass MAIN_MENU_CLASS, PAUSE_CLASS, WORLD_SELECT_CLASS, CREATE_WORLD_CLASS, GAME_OVER_CLASS,
                         MOD_LIST_CLASS, OPTIONS_CLASS;

static jclass g_guis_ext;
static jmethodID m_screen_opening;

/* game.h g_forge_screen_open_hook: Guis.engineScreenOpening posts GuiOpenEvent with vanilla's class for it */
static int screen_opening(Game *g, const char *name) {
    JNIEnv *env = fj_get_env();
    jint r;
    (void)g;
    if (!env || !g_guis_ext || !m_screen_opening) return 0;
    jstring n = name ? fj_str(env, name) : NULL;
    mods_lock_forge();
    r = (*env)->CallStaticIntMethod(env, g_guis_ext, m_screen_opening, n);
    mods_unlock();
    if (n) (*env)->DeleteLocalRef(env, n);
    if (fj_check(env, "Guis.engineScreenOpening")) return 0;
    return r;
}

static jint JNICALL n_creative_tab(JNIEnv *env, jclass c) { (void)env; (void)c; return gui_creative_selected_tab(); }

/* Engine.screenSlot: what slot n of the engine's open container screen holds (vanilla's Slot.getStack on the
 * screen's container), as a stack's NBT, a zero-length array for nothing; null when no container screen is up or it
 * has no such slot */
static jbyteArray JNICALL n_screen_slot(JNIEnv *env, jclass c, jint n) {
    int geom[4];
    (void)c;
    if (!ext_client_thread() || !g_game.screen || !net_gui_vanilla_container(g_game.screen, geom)) return NULL;
    ContainerScreen *cs = g_game.screen->data;
    if (n < 0 || n >= cs->c.count) return NULL;
    const ItemStack *st = cs->c.slots[n].st;
    if (!st || stack_empty(st)) return (*env)->NewByteArray(env, 0);
    Nbt *t = stack_to_nbt(st, "");
    jbyteArray a = t ? fj_nbt_to_java(env, t) : NULL;
    nbt_free(t);
    return a;
}

/* [forgegui] Engine.screenButtons: the engine screen's own buttons (game.h screen_buttons_get) as {int[] (serial, id,
 * x, y, width, height, enabled, visible) each, String[] labels, [forgegui3] int[] {the buttonList.clear()s so far:
 * g_screen_list_clears}}; null without a screen */
static jobjectArray JNICALL n_screen_buttons(JNIEnv *env, jclass c) {
    ScreenButton b[MAX_SCREEN_BUTTONS];
    jint d[MAX_SCREEN_BUTTONS * 8];
    (void)c;
    /* [forgegui5] the screen the events are for: the press's old screen while its loop goes on (game.h) */
    if (!ext_client_thread() || !screen_event_screen()) return NULL;
    int n = screen_buttons_get(screen_event_screen(), b, MAX_SCREEN_BUTTONS);
    jclass oc = (*env)->FindClass(env, "java/lang/Object"), sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray res = oc ? (*env)->NewObjectArray(env, 3, oc, NULL) : NULL;
    jintArray jd = (*env)->NewIntArray(env, n * 8), jc = (*env)->NewIntArray(env, 1);
    jint clears = (jint)g_screen_list_clears;
    jobjectArray labels = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
    if (!res || !jd || !jc || !labels) { (*env)->ExceptionClear(env); return NULL; }
    for (int i = 0; i < n; i++) {
        jint *o = &d[i * 8];
        o[0] = (jint)b[i].serial; o[1] = b[i].id; o[2] = b[i].x; o[3] = b[i].y; o[4] = b[i].w; o[5] = b[i].h;
        o[6] = b[i].enabled; o[7] = b[i].visible;
        jstring l = fj_str(env, b[i].label);
        (*env)->SetObjectArrayElement(env, labels, i, l);
        if (l) (*env)->DeleteLocalRef(env, l);
    }
    if (n) (*env)->SetIntArrayRegion(env, jd, 0, n * 8, d);
    (*env)->SetObjectArrayElement(env, res, 0, jd);
    (*env)->SetObjectArrayElement(env, res, 1, labels);
    (*env)->SetIntArrayRegion(env, jc, 0, 1, &clears);
    (*env)->SetObjectArrayElement(env, res, 2, jc);
    (*env)->DeleteLocalRef(env, jc);
    (*env)->DeleteLocalRef(env, jd);
    (*env)->DeleteLocalRef(env, labels);
    (*env)->DeleteLocalRef(env, oc);
    (*env)->DeleteLocalRef(env, sc);
    return res;
}

/* [forgegui] Engine.setScreenButtons: the screen's own buttons as a mod left them in its buttonList */
static void JNICALL n_set_screen_buttons(JNIEnv *env, jclass c, jintArray data, jobjectArray labels) {
    ScreenButton b[MAX_SCREEN_BUTTONS];
    (void)c;
    if (!ext_client_thread() || !screen_event_screen() || !data || !labels) return;
    int n = (*env)->GetArrayLength(env, data) / 8, nl = (*env)->GetArrayLength(env, labels);
    if (n > nl) n = nl;
    if (n > MAX_SCREEN_BUTTONS) n = MAX_SCREEN_BUTTONS;
    jint *d = (*env)->GetIntArrayElements(env, data, NULL);
    if (!d) return;
    for (int i = 0; i < n; i++) {
        const jint *o = &d[i * 8];
        b[i].serial = (unsigned)o[0]; b[i].id = o[1]; b[i].x = o[2]; b[i].y = o[3]; b[i].w = o[4]; b[i].h = o[5];
        b[i].enabled = o[6] != 0; b[i].visible = o[7] != 0;
        jstring l = (jstring)(*env)->GetObjectArrayElement(env, labels, i);
        b[i].label[0] = 0;
        if (l) { fj_cstr(env, l, b[i].label, sizeof b[i].label); (*env)->DeleteLocalRef(env, l); }
    }
    (*env)->ReleaseIntArrayElements(env, data, d, JNI_ABORT);
    screen_buttons_set(screen_event_screen(), b, n);
}

/* [forgegui] Engine.bossBars: the bars the engine's HUD went through this frame (mods.h mods_boss_bars) as {long[]
 * (most, least significant bits of the uuid) each, String[] names, float[] percents, int[] (colour, overlay, flags)} */
static jobjectArray JNICALL n_boss_bars(JNIEnv *env, jclass c) {
    ModBossBar b[16];
    jlong u[32];
    jfloat pc[16];
    jint st[48];
    (void)c;
    if (!ext_client_thread()) return NULL;
    int n = mods_boss_bars(b, 16);
    jclass oc = (*env)->FindClass(env, "java/lang/Object"), sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray res = oc ? (*env)->NewObjectArray(env, 4, oc, NULL) : NULL;
    jlongArray ju = (*env)->NewLongArray(env, n * 2);
    jobjectArray names = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
    jfloatArray jp = (*env)->NewFloatArray(env, n);
    jintArray js = (*env)->NewIntArray(env, n * 3);
    if (!res || !ju || !names || !jp || !js) { (*env)->ExceptionClear(env); return NULL; }
    for (int i = 0; i < n; i++) {
        uint64_t hi = 0, lo = 0;
        for (int k = 0; k < 8; k++) { hi = hi << 8 | b[i].uuid[k]; lo = lo << 8 | b[i].uuid[8 + k]; }
        u[i * 2] = (jlong)hi; u[i * 2 + 1] = (jlong)lo;
        pc[i] = b[i].percent;
        st[i * 3] = b[i].color; st[i * 3 + 1] = b[i].overlay; st[i * 3 + 2] = b[i].flags;
        jstring s = fj_str(env, b[i].name);
        (*env)->SetObjectArrayElement(env, names, i, s);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    if (n) {
        (*env)->SetLongArrayRegion(env, ju, 0, n * 2, u);
        (*env)->SetFloatArrayRegion(env, jp, 0, n, pc);
        (*env)->SetIntArrayRegion(env, js, 0, n * 3, st);
    }
    (*env)->SetObjectArrayElement(env, res, 0, ju);
    (*env)->SetObjectArrayElement(env, res, 1, names);
    (*env)->SetObjectArrayElement(env, res, 2, jp);
    (*env)->SetObjectArrayElement(env, res, 3, js);
    (*env)->DeleteLocalRef(env, ju); (*env)->DeleteLocalRef(env, names);
    (*env)->DeleteLocalRef(env, jp); (*env)->DeleteLocalRef(env, js);
    (*env)->DeleteLocalRef(env, oc); (*env)->DeleteLocalRef(env, sc);
    return res;
}

/* [forgegui] Engine.ticketEvent: a Forge mod's ticket forced or unforced a chunk (ForgeChunkManager, Java's): the Lua
 * mods' ForceChunkEvent / UnforceChunkEvent, the ticket a {mod, type} table, as Forge's one bus would post them */
static void JNICALL n_ticket_event(JNIEnv *env, jclass c, jboolean force, jint dim, jint cx, jint cz, jstring mod, jint type) {
    char m[64] = "";
    (void)c;
    if (mod) fj_cstr(env, mod, m, sizeof m);
    mods_event_chunk_force(force ? 1 : 0, ext_world_of(dim, 0), dim, cx, cz, m, -2 /* LUA_NOREF */, type);
}

/* PlayerChunkMap.getEntry / PlayerChunkMapEntry: {sent, the entity ids of the entry's players...}, or null when the
 * server has no entry for the chunk (no player near it) */
static jintArray JNICALL n_chunk_entry(JNIEnv *env, jclass c, jint dim, jint cx, jint cz) {
    ServerPlayer *ps[64];
    jint v[65];
    int sent = 0;
    (void)c;
    World *w = ext_world_of(dim, 0);
    int n = w ? sv_chunkmap_entry_players(w, cx, cz, &sent, ps, 64) : -1;
    if (n < 0) return NULL;
    v[0] = sent;
    for (int i = 0; i < n; i++) v[i + 1] = ps[i]->p->e.id;
    jintArray a = (*env)->NewIntArray(env, n + 1);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, n + 1, v);
    return a;
}

static void fml_win_finished(Game *g);   /* forge_fml.inc: GuiWinGame's onFinished */

/* r4: Minecraft.updateDisplay - what a mod drew outside the engine's passes (its LoadingScreenRenderer's frame while
 * it works: GuiOps' loose recording) over the window, in the GUI's scaled pixels unless it set a projection of its own,
 * then the frame swapped onto the window as Display.update swaps it */
static void JNICALL n_present(JNIEnv *env, jclass c, jobjectArray rec) {
    (void)c;
    Game *g = &g_game;
    if (g_server.thread && net_thread_is_current(g_server.thread)) return;
    if (g->display_width <= 0 || g->display_height <= 0) return;
    if (rec) {
        glViewport(0, 0, g->display_width, g->display_height);
        gui_begin_2d(g);
        forge_gui_replay(env, rec, 1);
    }
    game_present_frame();
}

/* r4: vanilla's GuiCrafting a mod shows over a ContainerWorkbench it made on the client, with no window the server
 * opened: the engine's crafting table screen, recipe book and all, over the client's own grid, clicks and recipe
 * placements sent under the container's window id (net_gui.c net_gui_local_window) */
static jboolean JNICALL n_open_local_window(JNIEnv *env, jclass c, jstring type, jint window_id, jstring title) {
    char t[64], n[160] = "";
    (void)c;
    if (g_server.thread && net_thread_is_current(g_server.thread)) return JNI_FALSE;
    if (!g_game.world || !g_game.player) return JNI_FALSE;
    fj_cstr(env, type, t, sizeof t);
    if (title) fj_cstr(env, title, n, sizeof n);
    Screen *s = net_gui_local_window(&g_game, (int)window_id, t, n);
    if (!s) return JNI_FALSE;
    g_forge_screen_event_posted = 1;
    game_display_screen(&g_game, s);
    g_forge_screen_event_posted = 0;
    return JNI_TRUE;
}

/* Minecraft.displayGuiScreen of one of vanilla's own screens (new GuiOptions(...), new GuiScreenOptionsSounds(...)):
 * the engine's screen of that class, after GuiOpenEvent was posted for it; 0 when the engine has no such screen.
 * arg: GuiChat's text to open with */
static jboolean JNICALL n_open_engine_screen(JNIEnv *env, jclass c, jstring name, jstring arg) {
    char n[64], a[256] = "";
    Screen *s = NULL;
    (void)c;
    if (g_server.thread && net_thread_is_current(g_server.thread)) return JNI_FALSE;
    fj_cstr(env, name, n, sizeof n);
    if (arg) fj_cstr(env, arg, a, sizeof a);
    /* back to the container screen a mod's screen was shown over (JEI's recipes closing to their parent screen):
     * that screen, still open, as vanilla's displayGuiScreen(parent) shows the same GuiContainer again */
    int kg[4];
    const char *kept = game_kept_screen() ? net_gui_vanilla_container(game_kept_screen(), kg) : NULL;
    if (kept && !strcmp(kept, n)) {
        g_forge_screen_event_posted = 1;
        game_resume_screen(&g_game);
        g_forge_screen_event_posted = 0;
        return JNI_TRUE;
    }
    int in_world = g_game.world && g_game.player;
    const ScreenClass *top = g_game.world ? &PAUSE_CLASS : &MAIN_MENU_CLASS;
    Screen *(*sub)(Screen *) = !strcmp(n, "GuiScreenOptionsSounds") ? screen_sounds : !strcmp(n, "GuiVideoSettings") ? screen_video_settings
        : !strcmp(n, "GuiControls") ? screen_controls : !strcmp(n, "GuiLanguage") ? screen_language
        : !strcmp(n, "ScreenChatOptions") ? screen_chat_options : !strcmp(n, "GuiScreenResourcePacks") ? screen_resource_packs
        : !strcmp(n, "GuiCustomizeSkin") ? screen_skin_customisation : !strcmp(n, "GuiSnooper") ? screen_snooper : NULL;
    if (g_game.world && g_game.player && (!strcmp(n, "GuiInventory") || !strcmp(n, "GuiContainerCreative")))
        s = screen_inventory();                  /* a mod's displayGuiScreen(new GuiInventory(player)) */
    else if (g_game.world && g_game.player && !strcmp(n, "GuiScreenAdvancements"))
        s = screen_advancements();
    else if (sub) {
        /* a sub screen of the options keeps only its parents' classes (the way back) */
        Screen *opt = screen_options_for(top);
        s = sub(opt);
        free(opt->data);
        free(opt);
    } else if (!strcmp(n, "GuiChat")) {
        if (in_world) s = screen_chat(a);
    } else if (!strcmp(n, "GuiInventory") || !strcmp(n, "GuiContainerCreative")) {
        if (in_world) s = screen_inventory();      /* the creative one in creative mode, as the inventory key opens */
    } else if (!strcmp(n, "GuiScreenAdvancements")) {
        if (in_world) s = screen_advancements();
    } else if (!strcmp(n, "GuiMultiplayer")) {
        s = screen_multiplayer(NULL);
    } else if (!strcmp(n, "GuiWinGame")) {
        s = screen_win_game(a[0] == '1', fml_win_finished);   /* [fgmisc] the credits, onFinished at their end */
    } else if (!strcmp(n, "GuiStats")) {
        if (in_world) s = screen_statistics();
    } else if (!strcmp(n, "GuiEditSign")) {
        int x, y, z;
        if (in_world && sscanf(a, "%d %d %d", &x, &y, &z) == 3) s = screen_sign_editor(x, y, z);
    } else {
        static const ScreenClass *const TOP[] = {&MAIN_MENU_CLASS, &PAUSE_CLASS, &WORLD_SELECT_CLASS, &CREATE_WORLD_CLASS,
                                                 &GAME_OVER_CLASS, &MOD_LIST_CLASS, &OPTIONS_CLASS};
        for (size_t i = 0; i < sizeof TOP / sizeof TOP[0] && !s; i++)
            if (!strcmp(TOP[i]->name, n)) s = screen_recreate(TOP[i], top);
    }
    if (!s) return JNI_FALSE;
    g_forge_screen_event_posted = 1;
    game_display_screen(&g_game, s);
    g_forge_screen_event_posted = 0;
    return JNI_TRUE;
}

/* game.h g_forge_screen_event_hook: the GuiScreenEvents of the engine's own screens (slopcraft.forge.Guis,
 * engineScreenDraw / engineScreenInput), the screen named as vanilla's class for it and, for a container, placed */
static jmethodID m_screen_draw, m_screen_input;
static jfieldID f_action_serial;   /* [forgegui] Guis.actionSerial: ActionPerformedEvent.Pre's button after setButton */
static jfieldID f_action_data, f_action_label;   /* [forgegui2] Guis.actionData / actionLabel: a mod's button it picked */
static jfieldID f_mod_pressed;   /* [forgegui3] Guis.modPressed: GSE_MOD_PRESS pressed a Forge mod's button (its place + 1) */

/* [forgegui2] the Forge mod's button a Pre handler's setButton picked: the screen's actionPerformed gets it (game.c) */
static void forge_action_mod_button(JNIEnv *env) {
    if (!f_action_data || !f_action_label) return;
    jintArray d = (jintArray)(*env)->GetStaticObjectField(env, g_guis_ext, f_action_data);
    jstring l = (jstring)(*env)->GetStaticObjectField(env, g_guis_ext, f_action_label);
    jint v[7];
    if (d && (*env)->GetArrayLength(env, d) >= 7) {
        (*env)->GetIntArrayRegion(env, d, 0, 7, v);
        const char *label = l ? (*env)->GetStringUTFChars(env, l, NULL) : NULL;
        screen_action_mod_button(v[0], v[1], v[2], v[3], v[4], v[5], v[6], label ? label : "");
        if (label) (*env)->ReleaseStringUTFChars(env, l, label);
    }
    if (d) (*env)->DeleteLocalRef(env, d);
    if (l) (*env)->DeleteLocalRef(env, l);
}

static int screen_event(Game *g, int what, int a, int b, int c, float partial) {
    JNIEnv *env = fj_get_env();
    /* {guiLeft, guiTop, xSize, ySize} and, for a container, {hoveredSlot, n, (x, y, code) * n}: its slots in the
     * window's order, code -1 - the index in the player's inventory for a player's slot, 0 for the screen's own;
     * then, for a screen with a recipe book (the inventory, the crafting table), {visible, xOffset, width, height,
     * tabs} - GuiRecipeBook's fields */
    jint geom[6 + MAX_SLOTS * 3 + 5] = {0, 0, 0, 0};
    int len = 4, gq[4] = {0, 0, 0, 0};
    const char *name;
    jint r = 0;
    /* [forgegui5] the screen the event is for: the press's old screen while its loop goes on over it (game.h
     * screen_event_old: the what Guis gets has GSE_OLD, the view of it Guis kept at its GSE_CLOSE) */
    Screen *es = screen_event_screen();
    if (!env || !g_guis_ext || !m_screen_draw || !m_screen_input || !es) return 0;
    if (screen_event_old() && what != GSE_DRAW) what |= GSE_OLD;
    name = net_gui_vanilla_container(es, gq);
    if (name) {
        const ContainerScreen *cs = es->data;
        int n = cs->c.count < MAX_SLOTS ? cs->c.count : MAX_SLOTS;
        geom[4] = cs->hovered;
        geom[5] = n;
        for (int i = 0; i < n; i++) {
            const CSlot *s = &cs->c.slots[i];
            geom[6 + i * 3] = s->x;
            geom[7 + i * 3] = s->y;
            geom[8 + i * 3] = s->inv == INV_PLAYER && s->index >= 0 && s->index <= 40 ? -1 - s->index : 0;
        }
        len = 6 + n * 3;
        int book[5];
        if ((!strcmp(name, "GuiInventory") || !strcmp(name, "GuiCrafting")) && recipe_book_state(book)) {
            for (int i = 0; i < 5; i++) geom[len + i] = book[i];
            len += 5;
        }
    } else {
        name = es->cls->name;
    }
    for (int i = 0; i < 4; i++) geom[i] = gq[i];
    if (!name || strncmp(name, "Gui", 3) || strchr(name, ' ')) return 0;          /* a Forge mod's own screen */
    jstring n = fj_str(env, name);
    jintArray jg = (*env)->NewIntArray(env, len);
    if (jg) (*env)->SetIntArrayRegion(env, jg, 0, len, geom);
    mods_lock_forge();
    if (what == GSE_DRAW) {
        jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_guis_ext, m_screen_draw, n, jg,
                                                                      es->width, es->height, a, b, partial);
        mods_unlock();
        if (!fj_check(env, "Guis.engineScreenDraw") && res) {
            forge_gui_replay(env, res, 1);
            (*env)->DeleteLocalRef(env, res);
        }
    } else {
        r = (*env)->CallStaticBooleanMethod(env, g_guis_ext, m_screen_input, n, what, a, b, c, jg,
                                            es->width, es->height);
        mods_unlock();
        if (fj_check(env, "Guis.engineScreenInput")) r = 0;
        what &= ~GSE_OLD;
        /* [forgegui3] GSE_MOD_PRESS: whether a Forge mod's button was pressed - [forgegui4] its place among them + 1 -
         * (then, as after GSE_ACTION_PRE, the button setButton left) */
        if (what == GSE_MOD_PRESS)
            g_screen_mod_pressed = !r && f_mod_pressed ? (int)(*env)->GetStaticIntField(env, g_guis_ext, f_mod_pressed) : 0;
        if ((what == GSE_ACTION_PRE || (what == GSE_MOD_PRESS && g_screen_mod_pressed)) && !r && f_action_serial) {
            g_screen_action_serial = (unsigned)(*env)->GetStaticIntField(env, g_guis_ext, f_action_serial);
            if (!g_screen_action_serial) forge_action_mod_button(env);
        }
    }
    if (jg) (*env)->DeleteLocalRef(env, jg);
    if (n) (*env)->DeleteLocalRef(env, n);
    return r ? 1 : 0;
}

static jmethodID m_mod_config;

/* forge.h: Guis.modConfig */
int forge_mod_config(const char *modid, int open) {
    JNIEnv *env = fj_get_env();
    jboolean r;
    if (!env || !g_guis_ext || !m_mod_config || !modid) return 0;
    jstring id = fj_str(env, modid);
    mods_lock_forge();
    r = (*env)->CallStaticBooleanMethod(env, g_guis_ext, m_mod_config, id, open ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    if (id) (*env)->DeleteLocalRef(env, id);
    if (fj_check(env, "Guis.modConfig")) return 0;
    return r ? 1 : 0;
}

/* FML's ModList in level.dat (world.c): the Forge mods that loaded, as Host.modList describes them */
static void forge_mod_list_nbt(Nbt *list) {
    for (int i = 0; i < forge_mod_count(); i++) {
        const char *line = forge_mod_line(i);
        char f[8][192];
        int n = 0;
        if (!line) continue;
        for (const char *p = line; p && n < 8; n++) {
            const char *tab = strchr(p, '\t');
            size_t l = tab ? (size_t)(tab - p) : strlen(p);
            if (l >= sizeof f[0]) l = sizeof f[0] - 1;
            memcpy(f[n], p, l);
            f[n][l] = 0;
            p = tab ? tab + 1 : NULL;
        }
        if (n < 7 || strcmp(f[6], "loaded") || !f[0][0]) continue;
        Nbt *m = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_string(m, "ModId", f[0]);
        nbt_set_string(m, "ModVersion", f[2]);
    }
}

static void install_screens(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Guis");
    if (!c) { (*env)->ExceptionClear(env); return; }
    g_guis_ext = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_screen_opening = (*env)->GetStaticMethodID(env, g_guis_ext, "engineScreenOpening", "(Ljava/lang/String;)I");
    if (m_screen_opening) g_forge_screen_open_hook = screen_opening;
    else fj_check(env, "Guis.engineScreenOpening");
    m_screen_draw = (*env)->GetStaticMethodID(env, g_guis_ext, "engineScreenDraw", "(Ljava/lang/String;[IIIIIF)[Ljava/lang/Object;");
    m_screen_input = (*env)->GetStaticMethodID(env, g_guis_ext, "engineScreenInput", "(Ljava/lang/String;IIII[III)Z");
    if (m_screen_draw && m_screen_input) g_forge_screen_event_hook = screen_event;
    f_action_serial = (*env)->GetStaticFieldID(env, g_guis_ext, "actionSerial", "I");
    if (!f_action_serial) (*env)->ExceptionClear(env);
    f_action_data = (*env)->GetStaticFieldID(env, g_guis_ext, "actionData", "[I");
    if (!f_action_data) (*env)->ExceptionClear(env);
    f_action_label = (*env)->GetStaticFieldID(env, g_guis_ext, "actionLabel", "Ljava/lang/String;");
    if (!f_action_label) (*env)->ExceptionClear(env);
    f_mod_pressed = (*env)->GetStaticFieldID(env, g_guis_ext, "modPressed", "I");
    if (!f_mod_pressed) (*env)->ExceptionClear(env);
    else (*env)->ExceptionClear(env);                   /* an older shim posts no events for the engine's screens */
    m_mod_config = (*env)->GetStaticMethodID(env, g_guis_ext, "modConfig", "(Ljava/lang/String;Z)Z");
    if (!m_mod_config) fj_check(env, "Guis.modConfig");
    /* Forge's own language file, which its screens use (slopcraft.forge.Engine.forgeLang) */
    jclass e = (*env)->FindClass(env, "slopcraft/forge/Engine");
    jmethodID fl = e ? (*env)->GetStaticMethodID(env, e, "forgeLang", "()V") : NULL;
    if (fl) {
        (*env)->CallStaticVoidMethod(env, e, fl);
        fj_check(env, "Engine.forgeLang");
    } else fj_check(env, "Engine.forgeLang");
    if (e) (*env)->DeleteLocalRef(env, e);
}

/* mods.h g_mods_pack_read_hook: slopcraft.forge.client.SCResourceManager.packRead */
static jclass g_resman_cls;
static jmethodID m_pack_read;

static uint8_t *pack_read(const char *ns, const char *path, size_t *len) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_resman_cls || !m_pack_read) return NULL;
    jstring jn = fj_str(env, ns), jp = fj_str(env, path);
    jbyteArray a = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_resman_cls, m_pack_read, jn, jp);
    if (jn) (*env)->DeleteLocalRef(env, jn);
    if (jp) (*env)->DeleteLocalRef(env, jp);
    if (fj_check(env, "SCResourceManager.packRead") || !a) return NULL;
    jsize n = (*env)->GetArrayLength(env, a);
    uint8_t *d = xmalloc((size_t)n + 1);
    (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)d);
    d[n] = 0;
    (*env)->DeleteLocalRef(env, a);
    if (len) *len = (size_t)n;
    return d;
}

/* Minecraft.refreshResources after start-up: F3+T's reload (gui_resourcepacks.c), from the client's tick */
static void JNICALL n_reload_resources(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    if (g_server.thread && net_thread_is_current(g_server.thread)) return;
    game_refresh_resources(&g_game);
}

static void JNICALL n_packs_changed(JNIEnv *env, jclass c, jint count) {
    (void)env; (void)c;
    g_mods_pack_count = count;
}

static void install_packs(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/client/SCResourceManager");
    if (!c) { (*env)->ExceptionClear(env); return; }
    g_resman_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_pack_read = (*env)->GetStaticMethodID(env, g_resman_cls, "packRead", "(Ljava/lang/String;Ljava/lang/String;)[B");
    if (m_pack_read) g_mods_pack_read_hook = pack_read;
    else fj_check(env, "SCResourceManager.packRead");
}

/* {Minecraft.isGamePaused, PlayerList.getViewDistance} */
static jintArray JNICALL n_state(JNIEnv *env, jclass c) {
    jint v[2];
    jintArray a;
    (void)c;
    v[0] = g_game.is_game_paused;
    v[1] = server_is_running() && g_server.view_distance > 0 ? g_server.view_distance : 10;
    a = (*env)->NewIntArray(env, 2);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 2, v);
    return a;
}

/* World.getStrongPower / getRedstonePower / isBlockPowered / getRedstonePowerFromNeighbors */
static jint JNICALL n_redstone(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint y, jint z, jint what, jint facing) {
    World *w = ext_world_of(dim, remote);
    (void)env; (void)c;
    if (!w) return 0;
    switch (what) {
    case 0: {                     /* World.getStrongPower(pos): the most any neighbour gives it, as world.c's */
        int n = 0;
        for (int f = 0; f < 6; f++) {
            int v = world_get_strong_power(w, x + FACE_DX[f], y + FACE_DY[f], z + FACE_DZ[f], (Facing)f);
            if (v > n) n = v;
            if (n >= 15) break;
        }
        return n;
    }
    case 1: return world_get_redstone_power(w, x, y, z, (Facing)(facing < 0 || facing > 5 ? 0 : facing));
    case 2: return world_is_block_powered(w, x, y, z);
    default: return world_get_indirect_power(w, x, y, z);
    }
}

/* what an engine entity is, for the Java view to be made of: "player", "forge:<handle>" (a Forge mod's entity), or
 * its registry name ("minecraft:zombie"); null when there is no such entity */
static jstring JNICALL n_entity_kind(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    char s[160];
    (void)c;
    World *w = ext_world_of(dim, remote);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    if (!e) return NULL;
    if (e->kind == ENT_PLAYER) return fj_str(env, "player");
    if (e->type) {
        const ModEntityDef *d = mods_entity_def_by_id(e->type->legacy_id);
        if (d && d->java > 0) { snprintf(s, sizeof s, "forge:%d", d->java); return fj_str(env, s); }
        return fj_str(env, e->type->name);
    }
    return NULL;
}

/* EntityPlayer.sendMessage / sendStatusMessage: on the server, SPacketChat to that player; on the client, the chat
 * (or the action bar) itself */
static void JNICALL n_chat(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring json, jboolean action_bar) {
    char *j = fj_cstr_dup(env, json);
    (void)c;
    if (!j) return;
    if (!remote) {
        for (int i = 0; server_is_running() && i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (sp && sp->p && sp->p->e.id == id && sp->p->e.dimension == dim) { sv_send_chat_json(sp, j, action_bar ? 2 : 1); break; }
        }
    } else {
        NetTextEvent ev[16];
        int n = 0;
        char *t = net_text_format_events(j, ev, 16, &n);
        if (t) {
            if (action_bar) { snprintf(g_game.title_overlay, sizeof g_game.title_overlay, "%s", t); g_game.title_overlay_time = 60; }
            else game_chat(&g_game, "%s", t);
            free(t);
        }
    }
    free(j);
}


static void JNICALL n_explode(JNIEnv *env, jclass c, jint dim, jboolean remote, jint exploder, jdouble x, jdouble y, jdouble z,
                              jfloat size, jboolean fire, jboolean smoke) {
    (void)env; (void)c;
    World *w = ext_world_of(dim, remote);
    if (!w) return;
    world_new_explosion(w, exploder >= 0 ? world_entity_by_id(w, exploder) : NULL, x, y, z, size, fire, smoke);
}

/* an entity's identity: {UUID most, UUID least} as two longs, and its name (a player's profile name, an entity's
 * custom name, or null) - Entity.getUniqueID, EntityPlayer.getGameProfile */
static jlongArray JNICALL n_entity_uuid(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    (void)c;
    World *w = ext_world_of(dim, remote);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    if (!e) return NULL;
    jlong v[2] = {e->uuid_most, e->uuid_least};
    /* the client's own player, when the server is this process: the server's player is the same one, and a single
     * player world's saved UUID (level.dat's, a vanilla account's) is the one it has there - a mod comparing the two
     * sides' players (IndustrialCraft's request for a tile entity's fields) must find them equal */
    if (remote && e->kind == ENT_PLAYER && server_is_running())
        for (int i = 0; i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (!sp->p || strcmp(sp->name, entity_player_name(e))) continue;
            v[0] = sp->p->e.uuid_most;
            v[1] = sp->p->e.uuid_least;
            break;
        }
    if (e->kind == ENT_PLAYER && !v[0] && !v[1]) {
        uint8_t u[16];
        sv_offline_uuid(entity_player_name(e), u);
        for (int i = 0; i < 8; i++) { v[0] = (v[0] << 8) | u[i]; v[1] = (v[1] << 8) | u[8 + i]; }
    }
    jlongArray a = (*env)->NewLongArray(env, 2);
    if (a) (*env)->SetLongArrayRegion(env, a, 0, 2, v);
    return a;
}

static jstring JNICALL n_entity_name(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    (void)c;
    World *w = ext_world_of(dim, remote);
    Entity *e = w ? world_entity_by_id(w, id) : NULL;
    if (!e || e->kind != ENT_PLAYER) return NULL;
    return fj_str(env, entity_player_name(e));
}

static jstring JNICALL n_world_dir(JNIEnv *env, jclass c, jint dim) {
    char p[1100];
    (void)c;
    World *w = sv_world(dim);
    if (!w) w = sv_world(0);
    if (!w || !w->dir[0]) return NULL;
    if (dim == 0) snprintf(p, sizeof p, "%s", w->dir);
    else snprintf(p, sizeof p, "%s/DIM%d", w->dir, (int)dim);   /* jint is long in Java 8's win32 jni_md.h */
    return fj_str(env, p);
}

static jintArray JNICALL n_scaled(JNIEnv *env, jclass c) {
    (void)c;
    jint v[3] = {g_game.scaled_width, g_game.scaled_height, g_game.scale_factor};
    jintArray a = (*env)->NewIntArray(env, 3);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 3, v);
    return a;
}

/* a block id the engine already has - vanilla's, or a Lua mod's, registered before the Forge layer starts - which
 * Forge's registry must not hand a Forge block (slopcraft.forge.Registrar.reserveEngineBlockIds) */
static jboolean JNICALL n_block_taken(JNIEnv *env, jclass c, jint id) {
    (void)env; (void)c;
    return id >= 0 && id < 4096 && BLOCKS[id] ? JNI_TRUE : JNI_FALSE;
}

/* What the Lua mods registered, which Forge's registries have to know about for the two to share a world: one tab
 * separated line each (slopcraft.forge.Registrar.engineThings reads them).
 *   M  mod id                      a Lua mod (a Forge mod of the same id would clash on every name)
 *   B  id name material sound hardness resistance light states drop dropCount shape   a block (shape: 1 opaque, 2 full)
 *   I  id name maxStack block      an item; block is the block it places, or ""
 *   O  ore item                    an ore dictionary entry ("mod:name" or "mod:name@meta")
 *   D  id name                     a dimension
 *   E  name base                   a mob, and the vanilla type whose behaviour it starts from
 *   S  input output count xp       a smelting recipe (input "mod:name", "mod:name@meta" or "ore:name")
 *   R  index shaped w h result count cell...   a crafting recipe (shaped: w*h cells, "" empty; else the ingredients)
 * Java stands a block and an item in for each (so a Forge mod's inventory can hold a Lua mod's stack, its recipes
 * and ore names take it, and it sees the block in the world rather than air), gives the ore names to Forge's
 * OreDictionary and its FurnaceRecipes (an IndustrialCraft furnace smelts a Lua mod's ore) and keeps Forge mods off
 * the dimension ids; a mob's Java view (what a Forge mod's code is handed for
 * it: an event's entity, getEntitiesWithinAABB) is of its base type's class, as there is no class of its own. */
static jobjectArray JNICALL n_lua_registry(JNIEnv *env, jclass c) {
    char **lines = NULL, buf[768];
    int n = 0, cap = 0;
    (void)c;
#define LINE(...) do { snprintf(buf, sizeof buf, __VA_ARGS__); \
        if (n == cap) { cap = cap ? cap * 2 : 64; lines = xrealloc(lines, sizeof *lines * (size_t)cap); } \
        lines[n++] = xstrdup(buf); } while (0)
    for (int i = 0; i < mods_count(); i++) LINE("M\t%s", mods_id_at(i));
    for (int id = MOD_BLOCK_ID_FIRST; id < 4096; id++) {
        const ModBlockDef *d = mods_block_def(id);
        const Block *b = BLOCKS[id];
        if (!d || d->java > 0 || !b) continue;
        LINE("B\t%d\t%s:%s\t%s\t%s\t%g\t%g\t%d\t%d\t%s\t%d\t%d", id, d->mod, d->name, mods_material_name(d->material),
             mods_sound_name(d->sound), (double)d->hardness, (double)d->resistance, d->light,
             b->state_count > 0 ? b->state_count : 1, d->drop, d->drop_count, (d->opaque ? 1 : 0) | (d->partial ? 0 : 2));
    }
    for (int id = MOD_ITEM_ID_FIRST; id < 4096; id++) {
        const Item *it = item_by_id(id);
        if (!it || it->mod_handle > 0 || !it->name || !strchr(it->name, ':')) continue;
        LINE("I\t%d\t%s\t%d\t%s", id, it->name, it->max_stack > 0 ? it->max_stack : 64, it->block ? it->block->name : "");
    }
    for (int i = 0; i < oredict_size(); i++) {
        const char *ore, *item;
        if (oredict_at(i, &ore, &item)) LINE("O\t%s\t%s", ore, item);
    }
    for (int i = 0; i < mods_dimension_count(); i++) {
        const ModDimensionDef *d = mods_dimension_at(i);
        if (d && d->id != 0) LINE("D\t%d\t%s:%s", d->id, d->mod, d->name);
    }
    for (int i = 0; g_mods_entity_count_hook && g_mods_entity_at_hook && i < g_mods_entity_count_hook(); i++) {
        const ModEntityDef *d = g_mods_entity_at_hook(i);
        if (d && d->java <= 0 && d->base[0]) LINE("E\t%s:%s\t%s", d->mod, d->name, d->base);
    }
    {
        const char *in, *out;
        int count;
        float xp;
        int shaped, rw, rh, rn;
        const char *res;
        const char *const *cells;
        for (int i = 0; crafting_mod_recipe_at(i, &shaped, &rw, &rh, &rn, &res, &count, &cells); i++) {
            int at = snprintf(buf, sizeof buf, "R\t%d\t%d\t%d\t%d\t%s\t%d", i, shaped, rw, rh, res, count);
            for (int k = 0; k < rn && at > 0 && at < (int)sizeof buf; k++)
                at += snprintf(buf + at, sizeof buf - (size_t)at, "\t%s", cells[k] ? cells[k] : "");
            if (at <= 0 || at >= (int)sizeof buf) continue;
            if (n == cap) { cap = cap ? cap * 2 : 64; lines = xrealloc(lines, sizeof *lines * (size_t)cap); }
            lines[n++] = xstrdup(buf);
        }
        for (int i = 0; crafting_smelting_at(i, &in, &out, &count, &xp); i++) LINE("S\t%s\t%s\t%d\t%g", in, out, count, (double)xp);
    }
    /* [luasys] the Lua mods' fluids, into Forge's FluidRegistry (Registrar.luaFluid): "F" and the line of mods.h
     * g_lua_fluids_hook, last, after the blocks they name have their stand-ins */
    if (g_lua_fluids_hook) {
        char *t = g_lua_fluids_hook();
        for (char *p = t, *nl; p && *p; p = nl ? nl + 1 : p + strlen(p)) {
            nl = strchr(p, '\n');
            if (nl) *nl = 0;
            if (*p) LINE("F\t%s", p);
            if (!nl) break;
        }
        free(t);
    }
    /* luareg: the numbers the Lua mods' potions, potion types, enchantments, biomes, professions and sound events
     * hold, which Registrar reserves in Forge's registries (mods_reg.c) */
    {
        char rl[300];
        for (int i = 0; mods_reg_lua_registry_line(i, rl, sizeof rl); i++) LINE("%s", rl);
    }
#undef LINE
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray a = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
    for (int i = 0; i < n; i++) {
        if (a) {
            jstring s = fj_str(env, lines[i]);
            (*env)->SetObjectArrayElement(env, a, i, s);
            if (s) (*env)->DeleteLocalRef(env, s);
        }
        free(lines[i]);
    }
    free(lines);
    if (sc) (*env)->DeleteLocalRef(env, sc);
    return a;
}

/* A Lua mod's crafting recipe as its Forge stand-in (slopcraft.forge.Recipes.LuaShaped / LuaShapeless) asks it:
 * IRecipe.matches / getCraftingResult over a crafting grid of any size, whose filled cells (at most 3 x 3 of them,
 * as the engine's recipes are) are matched by the engine against that one recipe. The result as NBT, or empty. */
static jbyteArray JNICALL n_lua_recipe_craft(JNIEnv *env, jclass c, jint index, jobjectArray grid, jint w, jint h) {
    ItemStack cells[9], out;
    jsize n = grid ? (*env)->GetArrayLength(env, grid) : 0;
    int x0 = w, y0 = h, x1 = -1, y1 = -1, ok = 0;
    jbyteArray a;
    (void)c;
    if (w < 1 || h < 1 || n < w * h) return (*env)->NewByteArray(env, 0);
    ItemStack *all = xcalloc((size_t)(w * h), sizeof *all);
    for (int i = 0; i < w * h; i++) {
        jbyteArray b = (jbyteArray)(*env)->GetObjectArrayElement(env, grid, i);
        jsize len = b ? (*env)->GetArrayLength(env, b) : 0;
        all[i] = stack_make(0, 0, 0);
        if (len > 0) {
            uint8_t *data = xmalloc((size_t)len);
            (*env)->GetByteArrayRegion(env, b, 0, len, (jbyte *)data);
            Nbt *t = nbt_parse(data, (size_t)len);
            free(data);
            if (t) { all[i] = stack_from_nbt(t); nbt_free(t); }
        }
        if (b) (*env)->DeleteLocalRef(env, b);
        if (stack_empty(&all[i])) continue;
        int x = i % w, y = i / w;
        if (x < x0) x0 = x;
        if (y < y0) y0 = y;
        if (x > x1) x1 = x;
        if (y > y1) y1 = y;
    }
    out = stack_make(0, 0, 0);
    if (x1 >= 0 && x1 - x0 < 3 && y1 - y0 < 3) {
        int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
        for (int y = 0; y < bh; y++)
            for (int x = 0; x < bw; x++) cells[y * bw + x] = all[(y0 + y) * w + x0 + x];
        ok = crafting_mod_recipe_match(index, cells, bw, bh, &out);
    }
    for (int i = 0; i < w * h; i++) stack_free(&all[i]);
    free(all);
    if (!ok || stack_empty(&out)) { stack_free(&out); return (*env)->NewByteArray(env, 0); }
    Nbt *t = stack_to_nbt(&out, "");
    size_t len = 0;
    uint8_t *data = nbt_serialize(t, &len);
    nbt_free(t);
    stack_free(&out);
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

/* who else has a command of this name: "minecraft", a Lua mod's id, or null (commands.c commands_owner) */
static jstring JNICALL n_command_owner(JNIEnv *env, jclass c, jstring name) {
    char n[128];
    (void)c;
    fj_cstr(env, name, n, sizeof n);
    const char *o = commands_owner(n);
    return o ? fj_str(env, o) : NULL;
}

/* Forge's OreDictionary entry for the engine's: a Lua mod's recipe that takes "ore:ingotCopper" takes a Forge mod's
 * copper ingot too (Registrar.forgeOres) */
static void JNICALL n_ore_add(JNIEnv *env, jclass c, jstring ore, jstring item) {
    char o[128], it[192];
    (void)c;
    fj_cstr(env, ore, o, sizeof o);
    fj_cstr(env, item, it, sizeof it);
    if (o[0] && it[0]) oredict_register(o, it);
}

/* and the other way: an entry the engine's ore dictionary gets once the layer is up (a Lua mod's "ready" phase)
 * goes to Forge's OreDictionary as it is made */
static jclass g_registrar_cls;
static jmethodID m_engine_ore;
static void ore_added(const char *ore, const char *item) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_registrar_cls) return;
    jstring o = fj_str(env, ore), i = fj_str(env, item);
    (*env)->CallStaticVoidMethod(env, g_registrar_cls, m_engine_ore, o, i);
    fj_check(env, "Registrar.engineOre");
    if (o) (*env)->DeleteLocalRef(env, o);
    if (i) (*env)->DeleteLocalRef(env, i);
}

static void install_ores(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Registrar");
    if (!c) { (*env)->ExceptionClear(env); return; }
    m_engine_ore = (*env)->GetStaticMethodID(env, c, "engineOre", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (!m_engine_ore) { (*env)->ExceptionClear(env); (*env)->DeleteLocalRef(env, c); return; }
    g_registrar_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    g_oredict_added_hook = ore_added;
}

/* org.lwjgl.input.Mouse: the pointer in window pixels from the bottom left, the buttons held, the window's size */
static jintArray JNICALL n_mouse(JNIEnv *env, jclass c) {
    int x = 0, y = 0, b = 0;
    (void)c;
    if (!game_script_mouse(&x, &y)) plat_get_mouse(&x, &y);   /* the pointer the engine's screens use */
    for (int i = 0; i < 3; i++) if (plat_mouse_down(i) || game_script_button_held(i)) b |= 1 << i;
    jint v[5] = {x, g_game.display_height - 1 - y, b, g_game.display_width, g_game.display_height};
    jintArray a = (*env)->NewIntArray(env, 5);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 5, v);
    return a;
}

/* a server player's permission level (the op level; cheats in single player make the host 4) */
static jint JNICALL n_perm_level(JNIEnv *env, jclass c, jint eid) {
    (void)env; (void)c;
    for (int i = 0; server_is_running() && i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (sp && sp->p && sp->p->e.id == eid) return sp->perm_level;
    }
    return 0;
}

/* a vanilla packet a mod built and sent to a player itself (slopcraft.forge.Packets): its protocol id and body, sent
 * as it is, for the few that carry the mod's own data and none of the engine's state - a boss bar (BossInfoServer:
 * Twilight Forest's bosses), a title, particles */
static jboolean JNICALL n_vanilla_packet(JNIEnv *env, jclass c, jint eid, jint id, jbyteArray body) {
    (void)c;
    if (id != SP_BOSS_BAR && id != SP_TITLE && id != SP_PARTICLES) return JNI_FALSE;
    for (int i = 0; server_is_running() && i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (!sp || !sp->p || sp->p->e.id != eid) continue;
        Buf b = {0};
        jsize n = body ? (*env)->GetArrayLength(env, body) : 0;
        if (n > 0) {
            jbyte *d = (*env)->GetByteArrayElements(env, body, NULL);
            buf_push(&b, d, (size_t)n);
            (*env)->ReleaseByteArrayElements(env, body, d, JNI_ABORT);
        }
        sv_pkt(sp, id, &b);
        return JNI_TRUE;
    }
    return JNI_FALSE;
}

/* ==================================================================================================================
 * The members of the engine's classes that used to answer a constant (forge stubs sweep): EntityPlayer's statistics,
 * its sleep, its main hand and its recipe book, the attribute instances of a living thing, the server's and the
 * level's facts. Each is the engine's own state, read or changed where vanilla's member reads or changes its own.
 * ================================================================================================================== */

static Player *ext_player(int dim, int remote, int id) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    return e && e->kind == ENT_PLAYER ? e->player : NULL;
}

/* EntityPlayerMP.addStat / takeStat and its StatisticsManagerServer (getStatFile): op 0 add value (and the stat
 * criteria's scores), 1 set it (unlockAchievement), 2 take (0, and the scores), 3 read. Only a server's player has
 * statistics of its own here; the client's are the table SPacketStatistics fills (Engine.clientStat). */
static jint JNICALL n_stat(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring name, jint op, jint value) {
    Player *p = remote ? NULL : ext_player(dim, 0, id);
    char n[160];
    (void)c;
    if (!p || !fj_cstr(env, name, n, sizeof n) || !n[0]) return 0;
    switch (op) {
    case 0: stat_add(p, n, value); break;
    case 1: stat_set_player(p, n, value); break;
    case 2: stat_take(p, n); break;
    default: break;
    }
    return stat_get_player(p, n);
}

/* ---- IAttributeInstance over the engine's ModifiableAttributeInstance (entity_living.c) of the twelve attributes
 * the engine has; a mod's own attribute stays the Java map's. */
static Living *ext_living(int dim, int remote, int id, Entity **out) {
    Entity *e = ext_entity(ext_world_of(dim, remote), id);
    *out = e;
    if (!e) return NULL;
    return e->lv ? e->lv : e->kind == ENT_PLAYER ? entity_living(e) : NULL;
}

/* op 0: registered (1/0), 1: getBaseValue, 2: setBaseValue (returns it), 3: getAttributeValue; NaN when the engine
 * has no such attribute for this entity, which the Java instance answers itself */
static jdouble JNICALL n_attr(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring name, jint op, jdouble value) {
    Entity *e;
    Living *lv = ext_living(dim, remote, id, &e);
    char n[64];
    (void)c;
    int a = attribute_by_name(fj_cstr(env, name, n, sizeof n));
    if (!lv || a < 0) return op == 0 ? 0.0 : NAN;
    if (op == 0) return lv->attr[a].registered ? 1.0 : 0.0;
    if (!lv->attr[a].registered) return NAN;
    switch (op) {
    case 1: return lv->attr[a].base;
    case 2: living_set_base(e, a, value); return lv->attr[a].base;
    case 3: return entity_attribute(e, a);
    default: return NAN;
    }
}

/* the instance's modifiers as vanilla's getModifiers has them: the entity's own, and the equipment's (which
 * vanilla's EntityLivingBase.onUpdate applies to the map as modifiers; the engine adds them up as it computes the
 * value), one replacing another of its UUID. Each "most least amount-bits op saved name". */
static jobjectArray JNICALL n_attr_mods(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring name) {
    Entity *e;
    Living *lv = ext_living(dim, remote, id, &e);
    char n[64], line[160];
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    (void)c;
    int a = attribute_by_name(fj_cstr(env, name, n, sizeof n));
    if (!sc) return NULL;
    if (!lv || a < 0 || !lv->attr[a].registered) return (*env)->NewObjectArray(env, 0, sc, NULL);
    const Attr *at = &lv->attr[a];
    ItemAttrMod im[24], tmp[16];
    int nim = 0;
    for (int s = EQ_MAINHAND; s <= EQ_HEAD; s++) {
        const ItemStack *st = entity_equipment(e, s);
        if (stack_empty(st)) continue;
        int k = stack_attribute_modifiers(st, s, tmp, 16);
        for (int i = 0; i < k; i++) {
            if (attribute_by_name(tmp[i].attr) != a) continue;
            int j = 0;
            while (j < nim && !(im[j].most == tmp[i].most && im[j].least == tmp[i].least)) j++;
            if (j < nim) im[j] = tmp[i];
            else if (nim < 24) im[nim++] = tmp[i];
        }
    }
    int own = 0;
    for (int i = 0; i < at->mod_count; i++) {
        int replaced = 0;
        for (int j = 0; j < nim && !replaced; j++) replaced = im[j].most == at->mods[i].uuid_most && im[j].least == at->mods[i].uuid_least;
        own += !replaced;
    }
    jobjectArray out = (*env)->NewObjectArray(env, own + nim, sc, NULL);
    int r = 0;
    for (int i = 0; out && i < at->mod_count; i++) {
        const AttrMod *m = &at->mods[i];
        int replaced = 0;
        for (int j = 0; j < nim && !replaced; j++) replaced = im[j].most == m->uuid_most && im[j].least == m->uuid_least;
        if (replaced) continue;
        union { double d; int64_t l; } u = {.d = m->amount};
        snprintf(line, sizeof line, "%lld %lld %lld %d %d %s", (long long)m->uuid_most, (long long)m->uuid_least,
                 (long long)u.l, m->op, m->saved, m->name);
        jstring s = fj_str(env, line);
        (*env)->SetObjectArrayElement(env, out, r++, s);
        (*env)->DeleteLocalRef(env, s);
    }
    for (int j = 0; out && j < nim; j++) {
        union { double d; int64_t l; } u = {.d = im[j].amount};
        /* the item's own modifier names (ItemStack.getAttributeModifiers): "Weapon modifier", "Armor modifier" or
         * the tag's Name; a saved one, as vanilla's AttributeModifier is by default */
        snprintf(line, sizeof line, "%lld %lld %lld %d 1 %s", (long long)im[j].most, (long long)im[j].least,
                 (long long)u.l, im[j].op, im[j].is_default ? (a == ATTR_ARMOR || a == ATTR_ARMOR_TOUGHNESS ? "Armor modifier" : "Weapon modifier") : "Modifier");
        jstring s = fj_str(env, line);
        (*env)->SetObjectArrayElement(env, out, r++, s);
        (*env)->DeleteLocalRef(env, s);
    }
    return out;
}

/* applyModifier (add) / removeModifier: on the entity's own list, which the server's tracker sends on as
 * SPacketEntityProperties when it changes; 0 when the engine has no such attribute */
static jboolean JNICALL n_attr_mod(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jstring name, jboolean add,
                                   jlong most, jlong least, jstring mod_name, jdouble amount, jint op, jboolean saved) {
    Entity *e;
    Living *lv = ext_living(dim, remote, id, &e);
    char n[64], mn[48];
    (void)c;
    int a = attribute_by_name(fj_cstr(env, name, n, sizeof n));
    if (!lv || a < 0 || !lv->attr[a].registered) return JNI_FALSE;
    if (add) living_add_modifier(e, a, most, least, fj_cstr(env, mod_name, mn, sizeof mn), amount, op, saved != 0);
    else living_remove_modifier(e, a, most, least);
    return JNI_TRUE;
}

/* what EntityPlayer reads of the engine's player: {main hand (EnumHandSide: 0 left, 1 right), sleeping, sleep timer,
 * bed x, y, z, a bed known, a spawn point set, its x, y, z, forced, ticks elytra flying, score}. The main hand is the
 * player's own option where it is known: the client's own player's options, the server's from its
 * CPacketClientSettings, another player on a client from its MAIN_HAND data parameter. */
static jintArray JNICALL n_player_state(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id) {
    Player *p = ext_player(dim, remote, id);
    jint v[15] = {0};
    jintArray a;
    (void)c;
    if (!p) return NULL;
    Entity *e = &p->e;
    if (remote) v[0] = g_game.player == p ? g_options.main_hand_right != 0 : !(e->lv && e->lv->left_handed);
    else {
        const ServerPlayer *sp = sv_player_of(e);
        v[0] = sp ? sp->settings.main_hand != 0 : 1;
    }
    v[1] = p->sleeping; v[2] = p->sleep_timer;
    v[3] = p->bed_x; v[4] = p->bed_y; v[5] = p->bed_z;
    v[6] = p->sleeping || p->bed_x || p->bed_y || p->bed_z;
    v[7] = p->has_spawn; v[8] = p->spawn_x; v[9] = p->spawn_y; v[10] = p->spawn_z; v[11] = p->spawn_forced;
    v[12] = e->lv ? e->lv->ticks_elytra_flying : 0;
    v[13] = p->score;
    a = (*env)->NewIntArray(env, 15);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 15, v);
    return a;
}

/* EntityPlayer.trySleep after Forge's PlayerSleepInBedEvent (which the Java posted): the engine's checks and
 * the sleep itself (glue.c), facing as the bed block's getBedDirection gave it; the SleepResult's ordinal */
static jint JNICALL n_sleep(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jint x, jint y, jint z, jint facing) {
    Player *p = ext_player(dim, remote, id);
    (void)env; (void)c;
    return p ? player_try_sleep_ex(&p->e, x, y, z, facing, 0) : 4;
}

/* EntityPlayer.wakeUpPlayer(immediately, updateWorldFlag, setSpawn); a server's player as EntityPlayerMP's (the
 * leave-bed animation to it and its trackers, and its position sent) */
static void JNICALL n_wake(JNIEnv *env, jclass c, jint dim, jboolean remote, jint id, jboolean immediately, jboolean set_spawn) {
    Player *p = ext_player(dim, remote, id);
    ServerPlayer *sp;
    (void)env; (void)c;
    if (!p) return;
    if (!remote && p->sleeping && (sp = sv_player_of(&p->e)) != NULL) sv_wake_player(sp, immediately != 0, set_spawn != 0);
    else player_wake_up_ex(p, immediately != 0, set_spawn != 0);
}

/* EntityPlayerMP.unlockRecipes / resetRecipes: the player's RecipeBookServer (advancements.c), whose changes go
 * out as SPacketRecipeBook (ADD at the next tick, REMOVE at once); the number of recipes it did not have */
static jint JNICALL n_recipes(JNIEnv *env, jclass c, jint dim, jint id, jobjectArray names, jboolean unlock) {
    Player *p = ext_player(dim, 0, id);
    jsize n = names ? (*env)->GetArrayLength(env, names) : 0;
    int done = 0;
    (void)c;
    if (!p || n <= 0) return 0;
    char **v = xcalloc((size_t)n, sizeof *v);
    for (jsize i = 0; i < n; i++) {
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, names, i);
        v[i] = s ? fj_cstr_dup(env, s) : NULL;
        if (s) (*env)->DeleteLocalRef(env, s);
        if (!v[i]) v[i] = xstrdup("");
    }
    if (unlock) {
        for (jsize i = 0; i < n; i++)
            if (v[i][0] && !adv_player_recipe_unlocked(p, v[i])) { adv_trigger_recipe_unlocked(p, v[i]); done++; }
    } else {
        server_recipe_book_remove(&p->e, (const char *const *)v, (int)n);
        done = (int)n;
    }
    for (jsize i = 0; i < n; i++) free(v[i]);
    free(v);
    return done;
}

/* MinecraftServer's and PlayerList's facts: {running, dedicated, pvp, allow nether, online mode, max players,
 * spawn protection, demo, allow flight, commands allowed for all, op permission level} */
static jintArray JNICALL n_server_info(JNIEnv *env, jclass c) {
    jint v[11] = {0};
    jintArray a;
    (void)c;
    v[0] = server_is_running(); v[1] = g_server.dedicated; v[2] = g_server.pvp; v[3] = g_server.allow_nether;
    v[4] = g_server.online_mode; v[5] = g_server.max_players; v[6] = g_server.spawn_protection; v[7] = g_server.demo;
    v[8] = g_server.allow_flight; v[9] = g_server.commands_allowed_for_all; v[10] = g_server.op_level;
    a = (*env)->NewIntArray(env, 11);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 11, v);
    return a;
}

/* MinecraftServer.getFolderName: the overworld's save directory's own name */
static jstring JNICALL n_server_folder(JNIEnv *env, jclass c) {
    (void)c;
    if (!server_is_running() || !g_server.world_dir[0]) return NULL;
    const char *d = g_server.world_dir, *s = d + strlen(d);
    while (s > d && (s[-1] == '/' || s[-1] == '\\')) s--;
    const char *b = s;
    while (b > d && b[-1] != '/' && b[-1] != '\\') b--;
    char name[256];
    snprintf(name, sizeof name, "%.*s", (int)(s - b), b);
    return fj_str(env, name);
}

/* PlayerList.canSendCommands(profile) and updatePermissionLevel(player) (server_players.c) */
static jboolean JNICALL n_can_send_commands(JNIEnv *env, jclass c, jstring name, jlong most, jlong least) {
    char n[64];
    uint8_t uuid[16];
    (void)c;
    if (!server_is_running()) return JNI_FALSE;
    uuid_to_bytes(most, least, uuid);
    return sv_can_send_commands(fj_cstr(env, name, n, sizeof n), uuid) ? JNI_TRUE : JNI_FALSE;
}

static void JNICALL n_update_permission(JNIEnv *env, jclass c, jint eid) {
    (void)env; (void)c;
    for (int i = 0; server_is_running() && i < g_server.player_count; i++) {
        ServerPlayer *sp = g_server.players[i];
        if (sp && sp->p && sp->p->e.id == eid) { sv_update_permission_level(sp); return; }
    }
}

/* WorldInfo's strings: "level_name" (getWorldName), "generator_options" (getGeneratorOptions) */
static jstring JNICALL n_world_info_string(JNIEnv *env, jclass c, jint dim, jboolean remote, jstring key) {
    World *w = ext_world_of(dim, remote);
    char k[32];
    (void)c;
    if (!w) return NULL;
    fj_cstr(env, key, k, sizeof k);
    if (!strcmp(k, "level_name")) return fj_str(env, w->info.level_name);
    if (!strcmp(k, "generator_options")) return fj_str(env, w->info.generator_options);
    return NULL;
}

/* ---- a mod's own Explosion object: doExplosionA (the rays, then the entities of its box, which Forge's Detonate
 * event may shorten, hurt and pushed) and doExplosionB (explosion.c) */

static jintArray JNICALL n_explosion_blocks(JNIEnv *env, jclass c, jint dim, jboolean remote, jint exploder, jdouble x,
                                            jdouble y, jdouble z, jfloat size) {
    World *w = ext_world_of(dim, remote);
    int *xyz = NULL, n;
    jintArray a;
    (void)c;
    if (!w) return NULL;
    n = explosion_affected_blocks(w, ext_entity(w, exploder), x, y, z, size, &xyz);
    a = (*env)->NewIntArray(env, n * 3);
    if (a && n) {
        jint *j = malloc(sizeof(jint) * (size_t)n * 3);   /* jint is long in Java 8's win32 jni_md.h */
        if (j) {
            for (int i = 0; i < n * 3; i++) j[i] = xyz[i];
            (*env)->SetIntArrayRegion(env, a, 0, n * 3, j);
            free(j);
        }
    }
    free(xyz);
    return a;
}

static jintArray JNICALL n_explosion_victims(JNIEnv *env, jclass c, jint dim, jboolean remote, jint exploder, jdouble x,
                                             jdouble y, jdouble z, jfloat size) {
    World *w = ext_world_of(dim, remote);
    Entity **hit = NULL;
    int n;
    jintArray a;
    (void)c;
    if (!w) return NULL;
    n = explosion_victims(w, ext_entity(w, exploder), x, y, z, size, &hit);
    jint *ids = xmalloc(sizeof *ids * (size_t)(n > 0 ? n : 1));
    for (int i = 0; i < n; i++) ids[i] = hit[i]->id;
    a = (*env)->NewIntArray(env, n);
    if (a && n) (*env)->SetIntArrayRegion(env, a, 0, n, ids);
    free(ids);
    free(hit);
    return a;
}

/* the entities hurt and pushed; {player id, knockback x, y, z} for each player pushed (playerKnockbackMap) */
static jdoubleArray JNICALL n_explosion_hit(JNIEnv *env, jclass c, jint dim, jboolean remote, jint exploder, jdouble x,
                                            jdouble y, jdouble z, jfloat size, jintArray ids) {
    World *w = ext_world_of(dim, remote);
    jsize n = ids ? (*env)->GetArrayLength(env, ids) : 0;
    Entity **players = NULL;
    double *kb = NULL;
    jdoubleArray a;
    (void)c;
    if (!w) return NULL;
    Entity **hit = xmalloc(sizeof *hit * (size_t)(n > 0 ? n : 1));
    int nhit = 0;
    if (n > 0) {
        jint *v = (*env)->GetIntArrayElements(env, ids, NULL);
        for (jsize i = 0; v && i < n; i++) {
            Entity *e = ext_entity(w, v[i]);
            if (e && !e->isDead) hit[nhit++] = e;
        }
        if (v) (*env)->ReleaseIntArrayElements(env, ids, v, JNI_ABORT);
    }
    int nkb = explosion_hit_entities(w, ext_entity(w, exploder), x, y, z, size, hit, nhit, &players, &kb);
    jdouble *out = xmalloc(sizeof *out * 4 * (size_t)(nkb > 0 ? nkb : 1));
    for (int i = 0; i < nkb; i++) { out[i * 4] = players[i]->id; out[i * 4 + 1] = kb[i * 3]; out[i * 4 + 2] = kb[i * 3 + 1]; out[i * 4 + 3] = kb[i * 3 + 2]; }
    a = (*env)->NewDoubleArray(env, nkb * 4);
    if (a && nkb) (*env)->SetDoubleArrayRegion(env, a, 0, nkb * 4, out);
    free(out);
    free(players);
    free(kb);
    free(hit);
    return a;
}

static void JNICALL n_explosion_destroy(JNIEnv *env, jclass c, jint dim, jboolean remote, jint exploder, jdouble x, jdouble y,
                                        jdouble z, jfloat size, jboolean fire, jboolean terrain, jboolean particles, jintArray xyz) {
    World *w = ext_world_of(dim, remote);
    jsize n = xyz ? (*env)->GetArrayLength(env, xyz) / 3 : 0;
    (void)c;
    if (!w) return;
    jint *v = n > 0 ? (*env)->GetIntArrayElements(env, xyz, NULL) : NULL;
    int *b = xmalloc(sizeof *b * 3 * (size_t)(n > 0 ? n : 1));
    for (jsize i = 0; v && i < n * 3; i++) b[i] = v[i];
    if (v) (*env)->ReleaseIntArrayElements(env, xyz, v, JNI_ABORT);
    explosion_destroy(w, ext_entity(w, exploder), x, y, z, size, fire != 0, terrain != 0, particles != 0, b, v ? (int)n : 0);
    free(b);
}

/* Minecraft.getCurrentServerData's address: "host:port" of the server the client is connected to, or null in a
 * single player game (whose session runs over the loopback, NetworkManager.isLocalChannel) or none at all */
static jstring JNICALL n_server_address(JNIEnv *env, jclass c) {
    char a[300];
    (void)c;
    if (g_net.state == NET_IDLE || g_net.local || !g_net.host[0]) return NULL;
    snprintf(a, sizeof a, "%s:%d", g_net.host, g_net.port);
    return fj_str(env, a);
}

/* Entity.writeToNBT of an engine entity on the server: its whole compound as the engine saves it (the type's own
 * fields, a Forge entity's writeEntityToNBT merged in; a player's inventory, ender chest and abilities), no "id" -
 * what a mod that carries a mob about (Carry On) or copies one keeps; empty when there is none */
static jbyteArray JNICALL n_entity_nbt(JNIEnv *env, jclass c, jint dim, jint id) {
    Entity *e = ext_entity(ext_world_of(dim, 0), id);
    size_t len = 0;
    uint8_t *data = NULL;
    jbyteArray a;
    (void)c;
    Nbt *t = e && !e->isDead && ext_server_thread() ? commands_entity_to_nbt(e, 0) : NULL;
    if (t) data = nbt_serialize(t, &len);
    nbt_free(t);
    a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

/* Entity.readFromNBT of an engine entity on the server: the compound read into the live entity (as /entitydata
 * does it; a player's through EntityPlayer.readEntityFromNBT) */
static jboolean JNICALL n_entity_nbt_set(JNIEnv *env, jclass c, jint dim, jint id, jbyteArray bytes) {
    Entity *e = ext_entity(ext_world_of(dim, 0), id);
    jsize n = bytes ? (*env)->GetArrayLength(env, bytes) : 0;
    (void)c;
    if (!e || n <= 0 || !ext_server_thread()) return JNI_FALSE;
    uint8_t *data = xmalloc((size_t)n);
    (*env)->GetByteArrayRegion(env, bytes, 0, n, (jbyte *)data);
    Nbt *t = nbt_parse(data, (size_t)n);
    free(data);
    if (!t) return JNI_FALSE;
    if (e->kind == ENT_PLAYER && e->player) player_load(e->player, t);
    else entity_read_nbt_live(e, t);
    nbt_free(t);
    return JNI_TRUE;
}

/* ---- SoundManager over the engine's mixer (net.minecraft.client.audio.SoundManager): op 0 tell the listeners
 * (subtitles) of an event played from a picked file; 1 stop by event and category (SoundManager.stop, "" any
 * event, -1 any category); 2 stop everything; 3 pause everything; 4 resume */
static void JNICALL n_sound_op(JNIEnv *env, jclass c, jint op, jstring event, jint category, jfloat x, jfloat y, jfloat z,
                               jfloat volume, jboolean attenuate) {
    char e[160];
    (void)c;
    if (g_server.thread && net_thread_is_current(g_server.thread)) return;   /* the client's thread only */
    fj_cstr(env, event, e, sizeof e);
    switch (op) {
    case 0: sound_notify_listeners(e, x, y, z, volume, attenuate != 0); break;
    case 1: sound_stop(e, category); break;
    case 2: sound_stop_all(); break;
    case 3: sound_pause_all(); break;
    case 4: sound_resume_all(); break;
    default: break;
    }
}

/* GameSettings.getSoundLevel / setSoundLevel: the options' level of a SoundCategory (its ordinal) */
static jfloat JNICALL n_sound_level(JNIEnv *env, jclass c, jint category, jboolean set, jfloat value) {
    (void)env; (void)c;
    if (category < 0 || category >= 10) return 0.0f;
    if (set) g_options.sound_volume[category] = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
    return g_options.sound_volume[category];
}

/* ---- ParticleManager's vanilla effects on the client's world (particles.c): op 0 addBlockDestroyEffects (a is the
 * state's legacy id << 4 | meta), 1 addBlockHitEffects (a is the side), 2 emitParticleAtEntity (a the entity, b the
 * EnumParticleTypes id, c the lifetime) */
static void JNICALL n_particle_op(JNIEnv *env, jclass c, jint op, jint dim, jint x, jint y, jint z, jint a, jint b, jint cc) {
    World *w = ext_world_of(dim, 1);
    (void)env; (void)c;
    if (!w || !ext_client_thread()) return;
    switch (op) {
    case 0: particles_add_block_destroy(w, x, y, z, block_state_from_legacy(a >> 4, a & 15)); break;
    case 1: if (a >= 0 && a < 6) particles_add_block_hit(w, x, y, z, (Facing)a); break;
    case 2: {
        Entity *e = ext_entity(w, a);
        if (e) particles_emit_at_entity(w, e, b, cc);
        break;
    }
    default: break;
    }
}

static const JNINativeMethod g_engine_natives[] = {
    NM("nParticleOp", "(IIIIIIII)V", n_particle_op),
    NM("nSoundOp", "(ILjava/lang/String;IFFFFZ)V", n_sound_op),
    NM("nSoundLevel", "(IZF)F", n_sound_level),
    NM("nEntityNbt", "(II)[B", n_entity_nbt),
    NM("nEntityNbtSet", "(II[B)Z", n_entity_nbt_set),
    NM("nServerAddress", "()Ljava/lang/String;", n_server_address),
    NM("nExplosionBlocks", "(IZIDDDF)[I", n_explosion_blocks),
    NM("nExplosionVictims", "(IZIDDDF)[I", n_explosion_victims),
    NM("nExplosionHit", "(IZIDDDF[I)[D", n_explosion_hit),
    NM("nExplosionDestroy", "(IZIDDDFZZZ[I)V", n_explosion_destroy),
    NM("nStat", "(IZILjava/lang/String;II)I", n_stat),
    NM("nAttr", "(IZILjava/lang/String;ID)D", n_attr),
    NM("nAttrMods", "(IZILjava/lang/String;)[Ljava/lang/String;", n_attr_mods),
    NM("nAttrMod", "(IZILjava/lang/String;ZJJLjava/lang/String;DIZ)Z", n_attr_mod),
    NM("nPlayerState", "(IZI)[I", n_player_state),
    NM("nSleep", "(IZIIIII)I", n_sleep),
    NM("nWake", "(IZIZZ)V", n_wake),
    NM("nRecipes", "(II[Ljava/lang/String;Z)I", n_recipes),
    NM("nServerInfo", "()[I", n_server_info),
    NM("nServerFolder", "()Ljava/lang/String;", n_server_folder),
    NM("nCanSendCommands", "(Ljava/lang/String;JJ)Z", n_can_send_commands),
    NM("nUpdatePermission", "(I)V", n_update_permission),
    NM("nWorldInfoString", "(IZLjava/lang/String;)Ljava/lang/String;", n_world_info_string),
    NM("nVanillaPacket", "(II[B)Z", n_vanilla_packet),
    NM("nPermLevel", "(I)I", n_perm_level),
    NM("nScaled", "()[I", n_scaled),
    NM("nMouse", "()[I", n_mouse),
    NM("nBlockTaken", "(I)Z", n_block_taken),
    NM("nLuaRegistry", "()[Ljava/lang/String;", n_lua_registry),
    NM("nOreAdd", "(Ljava/lang/String;Ljava/lang/String;)V", n_ore_add),
    NM("nCommandOwner", "(Ljava/lang/String;)Ljava/lang/String;", n_command_owner),
    NM("nWorldDir", "(I)Ljava/lang/String;", n_world_dir),
    NM("nEntityUuid", "(IZI)[J", n_entity_uuid),
    NM("nEntityName", "(IZI)Ljava/lang/String;", n_entity_name),
    NM("nExplode", "(IZIDDDFZZ)V", n_explode),
    NM("nClientPlayer", "()[I", n_client_player),
    NM("nServerDims", "()[I", n_server_dims),
    NM("nOpenDim", "(I)Z", n_open_dim),
    NM("nServerPlayers", "()[I", n_server_players),
    NM("nPlayerByName", "(Ljava/lang/String;)[I", n_player_by_name),
    NM("nRedstone", "(IZIIIII)I", n_redstone),
    NM("nPlaySound", "(Ljava/lang/String;FFFFFIZ)V", n_play_sound),
    NM("nWorld", "(IZIIIIIIIIZ)V", n_world),
    NM("nState", "()[I", n_state),
    NM("nAbilities", "(IZI)[F", n_abilities),
    NM("nXpLevel", "(IZII)V", n_xp_level),
    NM("nEntityInt", "(IZILjava/lang/String;ZI)I", n_entity_int),
    NM("nEntityFloat", "(IZILjava/lang/String;ZF)F", n_entity_float),
    NM("nReloadRenderers", "()V", n_reload_renderers),
    NM("nClientStat", "(Ljava/lang/String;)I", n_client_stat),
    NM("nLangInject", "(Ljava/lang/String;Ljava/lang/String;)V", n_lang_inject),
    NM("nPacksChanged", "(I)V", n_packs_changed),
    NM("nReloadResources", "()V", n_reload_resources),
    NM("nOpenEngineScreen", "(Ljava/lang/String;Ljava/lang/String;)Z", n_open_engine_screen),
    NM("nOpenLocalWindow", "(Ljava/lang/String;ILjava/lang/String;)Z", n_open_local_window),
    NM("nPresent", "([Ljava/lang/Object;)V", n_present),
    NM("nChunkEntry", "(III)[I", n_chunk_entry),
    NM("nCreativeTab", "()I", n_creative_tab),
    NM("nScreenSlot", "(I)[B", n_screen_slot),
    NM("nScreenButtons", "()[Ljava/lang/Object;", n_screen_buttons),
    NM("nSetScreenButtons", "([I[Ljava/lang/String;)V", n_set_screen_buttons),
    NM("nBossBars", "()[Ljava/lang/Object;", n_boss_bars),
    NM("nTicketEvent", "(ZIIILjava/lang/String;I)V", n_ticket_event),
    NM("nEntitiesIn", "(IZIDDDDDD)[I", n_entities_in),
    NM("nSound", "(IZIDDDLjava/lang/String;IFF)V", n_sound),
    NM("nEvent", "(IZIIIIII)V", n_event),
    NM("nParticle", "(IZIDDDDDDI)V", n_particle),
    NM("nServerParticles", "(IIZDDDIDDDDII)V", n_server_particles),
    NM("nSpawnItem", "(IZDDD[BDDDI)I", n_spawn_item),
    NM("nSpawnXp", "(IDDDI)I", n_spawn_xp),
    NM("nLightning", "(IDDDZ)I", n_lightning),
    NM("nFire", "(IZII)V", n_fire),
    NM("nPotion", "(IZIIIIIZZ)[I", n_potion),
    NM("nLight", "(IZIIII)I", n_light),
    NM("nChunkBlocks", "(IZII)[C", n_chunk_blocks),
    NM("nSetAbilities", "(IZII)V", n_set_abilities),
    NM("nFood", "(IZIIFF)[F", n_food),
    NM("nGive", "(IZI[B)I", n_give),
    NM("nDestroy", "(IZIIIZ)Z", n_destroy),
    NM("nSchedule", "(IZIIIIII)V", n_schedule),
    NM("nRay", "(IZDDDDDDZZ)[D", n_ray),
    NM("nDifficulty", "(IZ)I", n_difficulty),
    NM("nXp", "(IZII)V", n_xp),
    NM("nBiome", "(IZII)I", n_biome),
    NM("nClipboard", "(Ljava/lang/String;)Ljava/lang/String;", n_clipboard),
    NM("nOverlayMessage", "(Ljava/lang/String;Z)V", n_overlay_message),
    NM("nVillage", "(IIIIII)[I", n_village),
    NM("nPlayerList", "()[Ljava/lang/String;", n_player_list),
    NM("nDynamicTexture", "(Ljava/lang/String;II[I)V", n_dynamic_texture),
    NM("nForceChunk", "(IIIZ)V", n_force_chunk),
    NM("nForcedMerge", "(I)V", n_forced_merge),
    NM("nChatGui", "(ILjava/lang/String;I)[Ljava/lang/String;", n_chat_gui),
    NM("nChunkInhabited", "(IZII)J", n_chunk_inhabited),
    NM("nClientFlags", "()[I", n_client_flags),
    NM("nIngameFocus", "(Z)V", n_ingame_focus),
    NM("nLanguages", "()[Ljava/lang/String;", n_languages),
    NM("nRunCommand", "(IIDDDLjava/lang/String;Z)I", n_run_command),
    NM("nCommandNames", "()[Ljava/lang/String;", n_command_names),
    NM("nItemPickup", "(III)V", n_item_pickup),
    NM("nSb", "(IZLjava/lang/String;Ljava/lang/String;I)[Ljava/lang/String;", n_sb),
    NM("nGlStrings", "()[Ljava/lang/String;", n_gl_strings),
    NM("nVillagerProfessions", "([Ljava/lang/String;)V", n_villager_professions),
    NM("nVillagerTrade", "(II[B[B[BIIZ)V", n_villager_trade),
    NM("nVillageIds", "(I)[I", n_village_ids),
    NM("nVillageOp", "(IIIIJJI)I", n_village_op),
    NM("nJavaEntities", "()[I", n_java_entities),
    NM("nVanillaTile", "(IIII)[B", n_vanilla_tile),
    NM("nVanillaTileSet", "(IIII[B)V", n_vanilla_tile_set),
    NM("nContainerSlot", "(IIIII)[B", n_container_slot),
    NM("nContainerSetSlot", "(IIIII[B)V", n_container_set_slot),
    NM("nContainerFillLoot", "(IIII)V", n_container_fill_loot),
    NM("nLuaRecipeCraft", "(I[[BII)[B", n_lua_recipe_craft),
    NM("nSoundFile", "(Ljava/lang/String;Ljava/lang/String;IFFFFFZZ)I", n_sound_file),
    NM("nSoundStop", "(I)V", n_sound_stop),
    NM("nSoundPick", "(Ljava/lang/String;)Ljava/lang/String;", n_sound_pick),
    NM("nSoundUpdate", "(IFFFFF)V", n_sound_update),
    NM("nSoundPlaying", "(I)Z", n_sound_playing),
    NM("nGameRule", "(IZLjava/lang/String;)Ljava/lang/String;", n_game_rule),
    NM("nItemEntity", "(IZI)[B", n_item_entity),
    NM("nItemEntitySet", "(IZI[BI)V", n_item_entity_set),
    NM("nEntityKind", "(IZI)Ljava/lang/String;", n_entity_kind),
    NM("nChat", "(IZILjava/lang/String;Z)V", n_chat),
    NM("nPlayerName", "()Ljava/lang/String;", n_player_name),
    NM("nPlayerUuid", "()Ljava/lang/String;", n_player_uuid),
    NM("nKeyRegister", "(Ljava/lang/String;Ljava/lang/String;I)I", n_key_register),
    NM("nKeyDown", "(I)Z", n_key_down),
    NM("nKeyConsume", "(I)Z", n_key_consume),
    NM("nKeyCode", "(I)I", n_key_code),
    NM("nKeySetCode", "(II)V", n_key_set_code),
    NM("nKeyDisplayName", "(I)Ljava/lang/String;", n_key_display),
    NM("nOptions", "()[I", n_options),
    NM("nLanguage", "()Ljava/lang/String;", n_language),
};

/* ------------------------------------------------------------------ slopcraft.forge.Net: named channels */

static jclass g_net_cls;
static jmethodID m_net_receive;

static void net_receive(void *ctx, const char *channel, int to_server, int eid, const char *player,
                        const uint8_t *data, size_t len) {
    JNIEnv *env = fj_get_env();
    int dim = 0;
    (void)ctx; (void)player;
    if (!env || !g_net_cls) return;
    if (to_server) {
        for (int i = 0; i < g_server.player_count; i++) {
            ServerPlayer *sp = g_server.players[i];
            if (sp && sp->p && sp->p->e.id == eid) { dim = sp->p->e.dimension; break; }
        }
    }
    jstring jc = fj_str(env, channel);
    jbyteArray a = (*env)->NewByteArray(env, (jsize)len);
    if (!jc || !a) {   /* the one that was made is still a local reference of a thread that never returns to Java */
        fj_check(env, "Net.receive");
        if (a) (*env)->DeleteLocalRef(env, a);
        if (jc) (*env)->DeleteLocalRef(env, jc);
        return;
    }
    if (len) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    (*env)->CallStaticVoidMethod(env, g_net_cls, m_net_receive, jc, to_server ? JNI_TRUE : JNI_FALSE, eid, dim, a);
    fj_check(env, "Net.receive");
    (*env)->DeleteLocalRef(env, a);
    (*env)->DeleteLocalRef(env, jc);
}

static jboolean JNICALL n_net_open(JNIEnv *env, jclass c, jstring ch) {
    char name[64];
    const char *err = NULL;
    (void)c;
    fj_cstr(env, ch, name, sizeof name);
    if (mods_channel_open(name, net_receive, NULL, &err)) return JNI_TRUE;
    log_warn("forge: channel %s: %s", name, err ? err : "refused");
    return JNI_FALSE;
}

static uint8_t *bytes_of(JNIEnv *env, jbyteArray a, size_t *len) {
    jsize n = a ? (*env)->GetArrayLength(env, a) : 0;
    uint8_t *d = xmalloc(n > 0 ? (size_t)n : 1);
    if (n > 0) (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)d);
    *len = (size_t)n;
    return d;
}

static jboolean JNICALL n_net_to_server(JNIEnv *env, jclass c, jstring ch, jbyteArray a) {
    char name[64];
    size_t n;
    (void)c;
    fj_cstr(env, ch, name, sizeof name);
    uint8_t *d = bytes_of(env, a, &n);
    int ok = mods_channel_send_to_server(name, d, n);
    free(d);
    return ok ? JNI_TRUE : JNI_FALSE;
}

static ModNetTarget target_of(jint kind, jint player, jint dim, jdouble x, jdouble y, jdouble z, jdouble range, jint entity) {
    ModNetTarget t;
    memset(&t, 0, sizeof t);
    t.kind = kind; t.player_eid = player; t.dimension = dim;
    t.x = x; t.y = y; t.z = z; t.range = range; t.entity_id = entity;
    return t;
}

static jint JNICALL n_net_send(JNIEnv *env, jclass c, jstring ch, jint kind, jint player, jint dim, jdouble x, jdouble y,
                               jdouble z, jdouble range, jint entity, jbyteArray a) {
    char name[64];
    size_t n;
    (void)c;
    fj_cstr(env, ch, name, sizeof name);
    ModNetTarget t = target_of(kind, player, dim, x, y, z, range, entity);
    uint8_t *d = bytes_of(env, a, &n);
    int sent = mods_channel_send(name, &t, d, n);
    free(d);
    return sent;
}

static jintArray JNICALL n_net_players(JNIEnv *env, jclass c, jint kind, jint player, jint dim, jdouble x, jdouble y,
                                       jdouble z, jdouble range, jint entity) {
    int ids[SERVER_MAX_PLAYERS];
    jint pairs[SERVER_MAX_PLAYERS * 2];
    (void)c;
    ModNetTarget t = target_of(kind, player, dim, x, y, z, range, entity);
    int n = mods_channel_players(&t, ids, SERVER_MAX_PLAYERS);
    if (n > SERVER_MAX_PLAYERS) n = SERVER_MAX_PLAYERS;
    for (int i = 0; i < n; i++) {
        pairs[i * 2] = ids[i];
        pairs[i * 2 + 1] = 0;
        for (int k = 0; k < g_server.player_count; k++) {
            ServerPlayer *sp = g_server.players[k];
            if (sp && sp->p && sp->p->e.id == ids[i]) { pairs[i * 2 + 1] = sp->p->e.dimension; break; }
        }
    }
    jintArray out = (*env)->NewIntArray(env, n * 2);
    if (out && n) (*env)->SetIntArrayRegion(env, out, 0, n * 2, pairs);
    return out;
}

static const JNINativeMethod g_net_natives[] = {
    NM("nOpen", "(Ljava/lang/String;)Z", n_net_open),
    NM("nToServer", "(Ljava/lang/String;[B)Z", n_net_to_server),
    NM("nSend", "(Ljava/lang/String;IIIDDDDI[B)I", n_net_send),
    NM("nPlayers", "(IIIDDDDI)[I", n_net_players),
};

/* ------------------------------------------------------------------ slopcraft.forge.Tiles: tile entities
 * The Forge layer is a ModTileProvider (mods_tiles.c): the Java TileEntity objects live in slopcraft.forge.Tiles,
 * keyed by the World view (dimension, client or server) and position; these callbacks are the engine telling it
 * when they come and go and asking for their records. */

static jclass g_tiles_cls;
static jmethodID m_t_load, m_t_unload, m_t_save, m_t_update, m_t_client, m_t_keep, m_t_tick, m_t_closed, m_t_read, m_t_tick_one;
static jmethodID m_t_slots, m_t_insert, m_t_extract;
static int g_tiles_provider = -1;

/* ---- a tile entity's IItemHandler, for the engine's hoppers (tile_tick.c): a stack crosses as its NBT, a zero
 * length array for an empty one, as everywhere else in the layer */
static jbyteArray t_stack_bytes(JNIEnv *env, const ItemStack *s) {
    if (stack_empty(s)) return (*env)->NewByteArray(env, 0);
    Nbt *c = stack_to_nbt(s, "");
    jbyteArray a = c ? fj_nbt_to_java(env, c) : NULL;
    nbt_free(c);
    return a;
}

static ItemStack t_stack_of(JNIEnv *env, jbyteArray a) {
    ItemStack st = stack_make(0, 0, 0);
    if (!a || (*env)->GetArrayLength(env, a) <= 0) return st;
    Nbt *c = fj_nbt_from_java(env, a);
    if (c) { st = stack_from_nbt(c); nbt_free(c); }
    return st;
}

static int t_item_slots(void *ctx, World *w, int x, int y, int z, int side) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !m_t_slots || w->is_remote) return -1;
    mods_lock_forge();
    jint n = (*env)->CallStaticIntMethod(env, g_tiles_cls, m_t_slots, w->dimension, x, y, z, side);
    mods_unlock();
    return fj_check(env, "Tiles.itemSlots") ? -1 : n;
}

static void t_item_insert(void *ctx, World *w, int x, int y, int z, int side, ItemStack *stack, int simulate) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !m_t_insert || w->is_remote || stack_empty(stack)) return;
    jbyteArray a = t_stack_bytes(env, stack);
    mods_lock_forge();
    jbyteArray r = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_tiles_cls, m_t_insert, w->dimension, x, y, z, side, a,
                                                              simulate ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    if (a) (*env)->DeleteLocalRef(env, a);
    if (fj_check(env, "Tiles.itemInsert") || !r) return;        /* nothing taken */
    stack_free(stack);
    *stack = t_stack_of(env, r);
    (*env)->DeleteLocalRef(env, r);
}

static void t_item_extract(void *ctx, World *w, int x, int y, int z, int side, int slot, int amount, int simulate,
                           ItemStack *out) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !m_t_extract || w->is_remote) return;
    mods_lock_forge();
    jbyteArray r = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_tiles_cls, m_t_extract, w->dimension, x, y, z, side, slot,
                                                              amount, simulate ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    if (fj_check(env, "Tiles.itemExtract") || !r) return;
    stack_free(out);
    *out = t_stack_of(env, r);
    (*env)->DeleteLocalRef(env, r);
}

static void t_load(void *ctx, World *w, int x, int y, int z, const Nbt *tag) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env) return;
    jbyteArray a = tag ? fj_nbt_to_java(env, tag) : NULL;
    (*env)->CallStaticVoidMethod(env, g_tiles_cls, m_t_load, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE, x, y, z, a);
    fj_check(env, "Tiles.load");
    if (a) (*env)->DeleteLocalRef(env, a);
}

static void t_read(void *ctx, World *w, int x, int y, int z, const Nbt *tag) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !tag) return;
    jbyteArray a = fj_nbt_to_java(env, tag);
    (*env)->CallStaticVoidMethod(env, g_tiles_cls, m_t_read, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE, x, y, z, a);
    fj_check(env, "Tiles.read");
    if (a) (*env)->DeleteLocalRef(env, a);
}

static void t_unload(void *ctx, World *w, int x, int y, int z, int removed) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env) return;
    (*env)->CallStaticVoidMethod(env, g_tiles_cls, m_t_unload, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE, x, y, z,
                                 removed ? JNI_TRUE : JNI_FALSE);
    fj_check(env, "Tiles.unload");
}

static Nbt *t_record(jmethodID m, const char *what, World *w, int x, int y, int z) {
    JNIEnv *env = fj_get_env();
    if (!env) return NULL;
    jbyteArray a = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_tiles_cls, m, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE, x, y, z);
    if (fj_check(env, what) || !a) return NULL;
    Nbt *t = fj_nbt_from_java(env, a);
    (*env)->DeleteLocalRef(env, a);
    return t;
}
static Nbt *t_save(void *ctx, World *w, int x, int y, int z) { (void)ctx; return t_record(m_t_save, "Tiles.save", w, x, y, z); }
static Nbt *t_update(void *ctx, World *w, int x, int y, int z) { (void)ctx; return t_record(m_t_update, "Tiles.updateTag", w, x, y, z); }

static void t_client(void *ctx, World *w, int x, int y, int z, const Nbt *tag, int action) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env) return;
    jbyteArray a = tag ? fj_nbt_to_java(env, tag) : NULL;
    (*env)->CallStaticVoidMethod(env, g_tiles_cls, m_t_client, w->dimension, x, y, z, a, action);
    fj_check(env, "Tiles.clientData");
    if (a) (*env)->DeleteLocalRef(env, a);
}

static int t_keep(void *ctx, World *w, int x, int y, int z, uint32_t old_state, uint32_t new_state) {
    JNIEnv *env = fj_get_env();
    int oid, nid, om, nm;
    (void)ctx;
    if (!env) return BS_ID(old_state) == BS_ID(new_state);
    om = block_state_to_legacy(old_state, &oid);
    nm = block_state_to_legacy(new_state, &nid);
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_tiles_cls, m_t_keep, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE,
                                                 x, y, z, (oid << 4) | (om & 15), (nid << 4) | (nm & 15));
    if (fj_check(env, "Tiles.keep")) return BS_ID(old_state) == BS_ID(new_state);
    return r ? 1 : 0;
}

static void t_tick(void *ctx, World *w) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env) return;
    (*env)->CallStaticVoidMethod(env, g_tiles_cls, m_t_tick, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE);
    fj_check(env, "Tiles.tick");
}

/* World.updateEntities' ITickable.update of one tile, in the engine's tickable order (tile_tick.c) */
static void t_tick_one(void *ctx, World *w, int x, int y, int z) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !m_t_tick_one) return;
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_tiles_cls, m_t_tick_one, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE, x, y, z);
    fj_check(env, "Tiles.tickOne");
    mods_unlock();
}

static void t_closed(void *ctx, World *w) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env) return;
    (*env)->CallStaticVoidMethod(env, g_tiles_cls, m_t_closed, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE);
    fj_check(env, "Tiles.worldClosed");
}

static void JNICALL n_tiles_block(JNIEnv *env, jclass c, jint block, jint metas) {
    (void)env; (void)c;
    if (g_tiles_provider >= 0) mods_tile_block(block, (uint16_t)metas, g_tiles_provider);
}

static void JNICALL n_tiles_id(JNIEnv *env, jclass c, jstring id) {
    char s[96];
    (void)c;
    fj_cstr(env, id, s, sizeof s);
    if (g_tiles_provider >= 0) mods_tile_id(s, g_tiles_provider);
}

static void JNICALL n_tiles_dirty(JNIEnv *env, jclass c, jint dim, jboolean remote, jint x, jint z) {
    (void)env; (void)c;
    World *w = ext_world_of(dim, remote);
    if (w) mods_tile_mark_dirty(w, x, z);
}

static jboolean JNICALL n_tiles_send(JNIEnv *env, jclass c, jint dim, jint x, jint y, jint z, jint action, jbyteArray a) {
    (void)c;
    World *w = ext_world_of(dim, 0);
    Nbt *t = fj_nbt_from_java(env, a);
    int ok = w && t && mods_tile_send_update(w, x, y, z, action, t);
    nbt_free(t);
    return ok ? JNI_TRUE : JNI_FALSE;
}

static const JNINativeMethod g_tiles_natives[] = {
    NM("nBlock", "(II)V", n_tiles_block),
    NM("nId", "(Ljava/lang/String;)V", n_tiles_id),
    NM("nMarkDirty", "(IZII)V", n_tiles_dirty),
    NM("nSendUpdate", "(IIIII[B)Z", n_tiles_send),
};

static void install_tiles(JNIEnv *env) {
    ModTileProvider p;
    if (!register_on(env, "slopcraft/forge/Tiles", g_tiles_natives, (int)(sizeof g_tiles_natives / sizeof g_tiles_natives[0]), &g_tiles_cls)) return;
#define TM(v, n, s) if (!((v) = (*env)->GetStaticMethodID(env, g_tiles_cls, (n), (s)))) { fj_check(env, "Tiles." n); g_tiles_cls = NULL; return; }
    TM(m_t_load, "load", "(IZIII[B)V");
    TM(m_t_unload, "unload", "(IZIIIZ)V");
    TM(m_t_save, "save", "(IZIII)[B");
    TM(m_t_update, "updateTag", "(IZIII)[B");
    TM(m_t_client, "clientData", "(IIII[BI)V");
    TM(m_t_keep, "keep", "(IZIIIII)Z");
    TM(m_t_tick, "tick", "(IZ)V");
    m_t_tick_one = (*env)->GetStaticMethodID(env, g_tiles_cls, "tickOne", "(IZIII)V");
    if (!m_t_tick_one) (*env)->ExceptionClear(env);      /* an older jar: its tiles tick together after vanilla's */
    TM(m_t_closed, "worldClosed", "(IZ)V");
    TM(m_t_read, "read", "(IZIII[B)V");
    TM(m_t_slots, "itemSlots", "(IIIII)I");
    TM(m_t_insert, "itemInsert", "(IIIII[BZ)[B");
    TM(m_t_extract, "itemExtract", "(IIIIIIIZ)[B");
#undef TM
    memset(&p, 0, sizeof p);
    p.item_slots = t_item_slots;
    p.item_insert = t_item_insert;
    p.item_extract = t_item_extract;
    p.load = t_load;
    p.unload = t_unload;
    p.save = t_save;
    p.update_tag = t_update;
    p.client_data = t_client;
    p.keep = t_keep;
    p.tick = t_tick;
    p.tick_one = m_t_tick_one ? t_tick_one : NULL;
    p.world_closed = t_closed;
    p.read = t_read;
    g_tiles_provider = mods_tile_provider(&p);
}

/* ------------------------------------------------------------------ slopcraft.forge.Events: the event bus
 * One listener on the engine's bus for every event type, at Forge's NORMAL priority and seeing cancelled events too
 * (a Forge handler that asks for them gets them; Events asks the Forge bus, which applies each handler's own
 * receiveCanceled). The event goes to Java as its fields - cancelled already when a Lua listener before it cancelled
 * it, so only the Forge handlers that receive cancelled events run, as on Forge's own bus, and a chat message as a
 * Lua listener rewrote it; a cancellation (or a handler's setCanceled(false)) and a changed amount come back. */

static jclass g_events_cls;
static jmethodID m_ev_fire;
static jfieldID f_ev_amount, f_ev_component;

static void tev_tick(World *w);

/* The events from MOD_EV_FIRST_GATED on (slopcraft.forge.GameEvents): Events.fireEx with the fields they add, and
 * what the handlers changed read back from GameEvents' out fields. They reach Java only while a Forge handler listens
 * for their class: GameEvents.gate says which, and is asked again whenever Forge's bus may have changed (every tick;
 * it answers -1, cheaply, when nothing did). */
static jclass g_game_events_cls;
static jmethodID m_ev_fire_ex, m_ge_gate;
static jfieldID f_ge_i0, f_ge_i1, f_ge_i2, f_ge_f0, f_ge_f1, f_ge_d0, f_ge_d1, f_ge_d2, f_ge_stacks, f_ge_list, f_ge_ents,
                f_ge_lines, f_ge_s1;

static void gate_refresh(JNIEnv *env) {
    if (!g_game_events_cls || !m_ge_gate) return;
    jbooleanArray m = (jbooleanArray)(*env)->CallStaticObjectMethod(env, g_game_events_cls, m_ge_gate);
    if (fj_check(env, "GameEvents.gate") || !m) return;
    jsize n = (*env)->GetArrayLength(env, m);
    jboolean *b = (*env)->GetBooleanArrayElements(env, m, NULL);
    for (int t = MOD_EV_FIRST_GATED; t < MOD_EV_COUNT; t++) {
        int i = t - MOD_EV_FIRST_GATED;
        mods_forge_gate(t, b && i < n && b[i]);
    }
    if (b) (*env)->ReleaseBooleanArrayElements(env, m, b, JNI_ABORT);
    (*env)->DeleteLocalRef(env, m);
}

static jintArray ints_to_java(JNIEnv *env, const int *v, int n) {
    jintArray a = (*env)->NewIntArray(env, n);
    if (a && n > 0) (*env)->SetIntArrayRegion(env, a, 0, n, (const jint *)v);
    return a;
}

/* an event's stack list as one NBT compound, {L: [stacks]} (GameEvents.readStacks) */
static jbyteArray stacks_to_java(JNIEnv *env, const ModEvent *ev) {
    if (!ev->stacks) return NULL;
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    Nbt *list = nbt_new(TAG_LIST, "L");
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < ev->nstacks; i++)
        nbt_add(list, stack_empty(&ev->stacks[i]) ? nbt_new(TAG_COMPOUND, "") : stack_to_nbt(&ev->stacks[i], ""));
    nbt_add(root, list);
    size_t len = 0;
    uint8_t *data = nbt_serialize(root, &len);
    nbt_free(root);
    jbyteArray a = (*env)->NewByteArray(env, (jsize)len);
    if (a && data) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, (const jbyte *)data);
    free(data);
    return a;
}

/* r4: the same list read back place for place, an empty compound an empty slot (a brewing stand's five slots) */
static void stacks_from_java_slots(JNIEnv *env, ModEvent *ev, jbyteArray a) {
    jsize n = (*env)->GetArrayLength(env, a);
    uint8_t *buf = xmalloc((size_t)n + 1);
    (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)buf);
    Nbt *root = nbt_parse(buf, (size_t)n);
    free(buf);
    const Nbt *list = root ? nbt_get(root, "L") : NULL;
    for (int i = 0; list && list->type == TAG_LIST && i < ev->nstacks && i < list->count; i++) {
        stack_free(&ev->stacks[i]);
        ev->stacks[i] = stack_from_nbt(list->children[i]);
    }
    nbt_free(root);
}

static void stacks_from_java(JNIEnv *env, ModEvent *ev, jbyteArray a) {
    jsize n = (*env)->GetArrayLength(env, a);
    uint8_t *buf = xmalloc((size_t)n + 1);
    (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)buf);
    Nbt *root = nbt_parse(buf, (size_t)n);
    free(buf);
    const Nbt *list = root ? nbt_get(root, "L") : NULL;
    int k = 0, cnt = list && list->type == TAG_LIST ? list->count : 0;
    ItemStack *out = cnt > 0 ? xcalloc((size_t)cnt, sizeof *out) : NULL;
    for (int i = 0; i < cnt; i++) {
        ItemStack s = stack_from_nbt(list->children[i]);
        if (stack_empty(&s)) { stack_free(&s); continue; }
        out[k++] = s;
    }
    nbt_free(root);
    mods_event_stacks_set(ev, out, k);
}

/* the engine's block states the events carry, as the legacy id << 4 | meta Events.stateOf reads */
static int legacy_state(int bs) {
    int id = 0, meta = block_state_to_legacy((BState)bs, &id);
    return (id << 4) | (meta & 15);
}

static void forge_event_ex(JNIEnv *env, ModEvent *ev, World *w) {
    int i0 = ev->i0, i1 = ev->i1, i2 = ev->i2;
    switch (ev->type) {
    case MOD_EV_HARVEST_DROPS: case MOD_EV_CROP_GROW_PRE: i0 = legacy_state(ev->i0); break;
    case MOD_EV_CROP_GROW_POST: i0 = legacy_state(ev->i0); i1 = legacy_state(ev->i1); break;
    case MOD_EV_NOTE_PLAY: i2 = legacy_state(ev->i2); break;
    case MOD_EV_NEIGHBOR_NOTIFY: case MOD_EV_LIVING_DESTROY_BLOCK: case MOD_EV_BREAK_SPEED: case MOD_EV_HARVEST_CHECK:
        i0 = legacy_state(ev->i0);
        break;
    default: break;
    }
    jstring s0 = ev->s0 ? fj_str(env, ev->s0) : NULL;
    const char *s1c = ev->replacement ? ev->replacement : ev->s1;
    jstring s1 = s1c ? fj_str(env, s1c) : NULL;
    jbyteArray st = stacks_to_java(env, ev);
    jintArray list = ev->list ? ints_to_java(env, ev->list, ev->nlist) : NULL;
    jintArray ents = NULL;
    if (ev->ents) {
        int *ids = xmalloc(sizeof(int) * (size_t)(ev->nents + 1));
        for (int i = 0; i < ev->nents; i++) ids[i] = ev->ents[i]->id;
        ents = ints_to_java(env, ids, ev->nents);
        free(ids);
    }
    jobjectArray lines = NULL;
    if (ev->lines) {
        jclass sc = (*env)->FindClass(env, "java/lang/String");
        lines = (*env)->NewObjectArray(env, ev->nlines, sc, NULL);
        for (int i = 0; lines && i < ev->nlines; i++) {
            jstring l = fj_str(env, ev->lines[i] ? ev->lines[i] : "");
            (*env)->SetObjectArrayElement(env, lines, i, l);
            (*env)->DeleteLocalRef(env, l);
        }
        (*env)->DeleteLocalRef(env, sc);
    }
    jint r = (*env)->CallStaticIntMethod(env, g_events_cls, m_ev_fire_ex, ev->type, w ? w->dimension : 0,
                                         w && w->is_remote ? JNI_TRUE : JNI_FALSE, ev->entity ? ev->entity->id : -1,
                                         ev->other ? ev->other->id : -1, ev->x, ev->y, ev->z, i0, i1, i2, s0, s1, ev->f0,
                                         ev->f1, ev->d0, ev->d1, ev->d2, st, list, ents, lines,
                                         ev->cancellable && ev->cancelled ? JNI_TRUE : JNI_FALSE);
    if (s0) (*env)->DeleteLocalRef(env, s0);
    if (s1) (*env)->DeleteLocalRef(env, s1);
    if (st) (*env)->DeleteLocalRef(env, st);
    if (list) (*env)->DeleteLocalRef(env, list);
    if (ents) (*env)->DeleteLocalRef(env, ents);
    if (lines) (*env)->DeleteLocalRef(env, lines);
    if (fj_check(env, "Events.fireEx")) return;
    if ((r & 3) == 1 && ev->cancellable) ev->cancelled = 1;
    else if ((r & 3) == 2 && ev->cancellable) ev->cancelled = 0;
    jclass g = g_game_events_cls;
#define GI(f) (*env)->GetStaticIntField(env, g, f)
#define GF(f) (*env)->GetStaticFloatField(env, g, f)
#define GD(f) (*env)->GetStaticDoubleField(env, g, f)
    switch (ev->type) {
    case MOD_EV_LIVING_FALL: ev->f0 = GF(f_ge_f0); ev->f1 = GF(f_ge_f1); break;
    case MOD_EV_LIVING_XP_DROP: case MOD_EV_ITEM_EXPIRE: case MOD_EV_PLAYER_SLEEP: ev->i0 = GI(f_ge_i0); break;
    case MOD_EV_LIVING_HEAL: case MOD_EV_LIVING_DAMAGE: ev->f0 = GF(f_ge_f0); break;
    case MOD_EV_LIVING_KNOCKBACK: ev->f0 = GF(f_ge_f0); ev->d0 = GD(f_ge_d0); ev->d1 = GD(f_ge_d1); break;
    case MOD_EV_BLOCK_CLICK: ev->result |= (r >> 2) & 3; break;
    case MOD_EV_CROP_GROW_PRE: case MOD_EV_CHECK_SPAWN: case MOD_EV_ALLOW_DESPAWN: ev->i1 = GI(f_ge_i1); break;
    case MOD_EV_ENDER_TELEPORT:
        ev->d0 = GD(f_ge_d0); ev->d1 = GD(f_ge_d1); ev->d2 = GD(f_ge_d2); ev->f0 = GF(f_ge_f0);
        break;
    case MOD_EV_NOTE_PLAY: ev->i0 = GI(f_ge_i0); ev->i1 = GI(f_ge_i1); break;
    case MOD_EV_HARVEST_DROPS: ev->f0 = GF(f_ge_f0); /* fall through - and the drops */
    case MOD_EV_LIVING_DROPS: case MOD_EV_ANVIL_UPDATE: case MOD_EV_USE_ITEM_FINISH: {
        jbyteArray a = (jbyteArray)(*env)->GetStaticObjectField(env, g, f_ge_stacks);
        if (a) { stacks_from_java(env, ev, a); (*env)->DeleteLocalRef(env, a); }
        if (ev->type == MOD_EV_ANVIL_UPDATE) { ev->i0 = GI(f_ge_i0); ev->i1 = GI(f_ge_i1); }
        break;
    }
    case MOD_EV_POTION_BREW_PRE: case MOD_EV_POTION_BREW_POST: {   /* r4: PotionBrewEvent's slots, setItem by place */
        jbyteArray a = (jbyteArray)(*env)->GetStaticObjectField(env, g, f_ge_stacks);
        if (a) { stacks_from_java_slots(env, ev, a); (*env)->DeleteLocalRef(env, a); }
        break;
    }
    case MOD_EV_FOV_UPDATE: case MOD_EV_BREAK_SPEED: ev->f1 = GF(f_ge_f1); break;
    case MOD_EV_HARVEST_CHECK: ev->i1 = GI(f_ge_i1); break;
    case MOD_EV_USE_HOE: case MOD_EV_ARROW_LOOSE: case MOD_EV_LOOTING_LEVEL: case MOD_EV_ITEM_FISHED:
    case MOD_EV_USE_ITEM_START: case MOD_EV_USE_ITEM_TICK: case MOD_EV_USE_ITEM_STOP:
        ev->i0 = GI(f_ge_i0);
        break;
    case MOD_EV_ARROW_NOCK: ev->i2 = GI(f_ge_i2); break;
    case MOD_EV_BABY_SPAWN: ev->i0 = GI(f_ge_i0); break;   /* [fgmisc] the child to be born (its id, -1 none) */
    case MOD_EV_CRITICAL_HIT: ev->i1 = GI(f_ge_i1); ev->f0 = GF(f_ge_f0); break;
    case MOD_EV_SLEEP_TIME_CHECK: case MOD_EV_SLEEP_LOCATION_CHECK: ev->i1 = GI(f_ge_i1); break;
    case MOD_EV_ANVIL_REPAIR: ev->f0 = GF(f_ge_f0); break;
    case MOD_EV_EXPLOSION_DETONATE: {
        jintArray a = (jintArray)(*env)->GetStaticObjectField(env, g, f_ge_list);
        if (a) {
            jsize n = (*env)->GetArrayLength(env, a);
            int *v = n > 0 ? xmalloc(sizeof(int) * (size_t)n) : NULL;
            if (n > 0) (*env)->GetIntArrayRegion(env, a, 0, n, (jint *)v);
            free(ev->list);
            ev->list = v;
            ev->nlist = n;
            (*env)->DeleteLocalRef(env, a);
        }
        jintArray b = (jintArray)(*env)->GetStaticObjectField(env, g, f_ge_ents);
        if (b) {
            /* the victims a handler kept, in the explosion's order */
            jsize n = (*env)->GetArrayLength(env, b);
            jint *ids = (*env)->GetIntArrayElements(env, b, NULL);
            int k = 0;
            for (int j = 0; j < ev->nents; j++) {
                int keep = 0;
                for (jsize i = 0; ids && i < n && !keep; i++) keep = ids[i] == ev->ents[j]->id;
                if (keep) ev->ents[k++] = ev->ents[j];
            }
            ev->nents = k;
            if (ids) (*env)->ReleaseIntArrayElements(env, b, ids, JNI_ABORT);
            (*env)->DeleteLocalRef(env, b);
        }
        break;
    }
    case MOD_EV_PLAY_SOUND: case MOD_EV_LOOT_TABLE_LOAD: {
        jstring js = (jstring)(*env)->GetStaticObjectField(env, g, f_ge_s1);
        if (js) {
            char *s = fj_cstr_dup(env, js);
            (*env)->DeleteLocalRef(env, js);
            if (s) { free(ev->replacement); ev->replacement = s; }
        }
        break;
    }
    case MOD_EV_ITEM_TOOLTIP: {
        jobjectArray a = (jobjectArray)(*env)->GetStaticObjectField(env, g, f_ge_lines);
        if (a) {
            jsize n = (*env)->GetArrayLength(env, a);
            char **out = n > 0 ? xmalloc(sizeof(char *) * (size_t)n) : NULL;
            int k = 0;
            for (jsize i = 0; i < n; i++) {
                jstring l = (jstring)(*env)->GetObjectArrayElement(env, a, i);
                char *s = l ? fj_cstr_dup(env, l) : NULL;
                if (l) (*env)->DeleteLocalRef(env, l);
                if (s) out[k++] = s;
            }
            mods_event_lines_set(ev, out, k);
            (*env)->DeleteLocalRef(env, a);
        }
        break;
    }
    default: break;
    }
#undef GI
#undef GF
#undef GD
    fj_check(env, "GameEvents' answer");
}

static void forge_event(void *ctx, ModEvent *ev) {
    JNIEnv *env = fj_get_env();
    World *w = ev->w ? ev->w : ev->entity ? ev->entity->world : NULL;
    int i0 = ev->i0;
    (void)ctx;
    if (ev->type == MOD_EV_TICK) tev_tick(w);
    if (!env || !g_events_cls) return;
    if (ev->type == MOD_EV_TICK || ev->type == MOD_EV_SERVER_TICK || ev->type == MOD_EV_WORLD_LOAD) gate_refresh(env);
    if (ev->type >= MOD_EV_FIRST_GATED) {
        if (m_ev_fire_ex) forge_event_ex(env, ev, w);
        forge_gl_settle();
        return;
    }
    if (ev->type == MOD_EV_BLOCK_BREAK || ev->type == MOD_EV_BLOCK_INTERACT) {
        int id = 0, meta = block_state_to_legacy((BState)ev->i0, &id);
        i0 = (id << 4) | (meta & 15);
    }
    const char *text = ev->type == MOD_EV_CHAT && ev->replacement ? ev->replacement : ev->s1;
    jstring s0 = ev->s0 ? fj_str(env, ev->s0) : NULL;
    jstring s1 = text ? fj_str(env, text) : NULL;
    jint r = (*env)->CallStaticIntMethod(env, g_events_cls, m_ev_fire, ev->type, w ? w->dimension : 0,
                                         w && w->is_remote ? JNI_TRUE : JNI_FALSE, ev->entity ? ev->entity->id : -1,
                                         ev->other ? ev->other->id : -1, ev->x, ev->y, ev->z, i0, ev->i1, s0, s1, ev->f0,
                                         ev->cancellable && ev->cancelled ? JNI_TRUE : JNI_FALSE);
    if (!fj_check(env, "Events.fire")) {
        if ((r & 3) == 1 && ev->cancellable) ev->cancelled = 1;
        else if ((r & 3) == 2 && ev->cancellable) ev->cancelled = 0;      /* a Forge handler's setCanceled(false) */
        if (ev->type == MOD_EV_BLOCK_INTERACT) ev->result |= (r >> 2) & 3;   /* RightClickBlock's useBlock / useItem DENY */
        if (ev->type == MOD_EV_ENTITY_HURT) ev->f0 = (*env)->GetStaticFloatField(env, g_events_cls, f_ev_amount);
        if (ev->type == MOD_EV_CHAT && f_ev_component) {
            /* ServerChatEvent.setComponent: the line NetHandlerPlayServer broadcasts instead of chat.type.text */
            jstring js = (jstring)(*env)->GetStaticObjectField(env, g_events_cls, f_ev_component);
            char *json = js ? fj_cstr_dup(env, js) : NULL;
            if (js) (*env)->DeleteLocalRef(env, js);
            if (json) { free(ev->component); ev->component = json; }
        }
    }
    if (s0) (*env)->DeleteLocalRef(env, s0);
    if (s1) (*env)->DeleteLocalRef(env, s1);
    forge_gl_settle();
}

static void install_events(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Events");
    if (!c) { (*env)->ExceptionClear(env); return; }
    g_events_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_ev_fire = (*env)->GetStaticMethodID(env, g_events_cls, "fire", "(IIZIIIIIIILjava/lang/String;Ljava/lang/String;FZ)I");
    f_ev_amount = (*env)->GetStaticFieldID(env, g_events_cls, "amount", "F");
    f_ev_component = (*env)->GetStaticFieldID(env, g_events_cls, "component", "Ljava/lang/String;");
    if (!f_ev_component) (*env)->ExceptionClear(env);   /* an older jar: no replaced chat lines */
    if (!m_ev_fire || !f_ev_amount) { fj_check(env, "Events"); g_events_cls = NULL; return; }
    m_ev_fire_ex = (*env)->GetStaticMethodID(env, g_events_cls, "fireEx",
                                             "(IIZIIIIIIIILjava/lang/String;Ljava/lang/String;FFDDD[B[I[I[Ljava/lang/String;Z)I");
    jclass ge = (*env)->FindClass(env, "slopcraft/forge/GameEvents");
    if (m_ev_fire_ex && ge) {
        g_game_events_cls = (jclass)(*env)->NewGlobalRef(env, ge);
        (*env)->DeleteLocalRef(env, ge);
        m_ge_gate = (*env)->GetStaticMethodID(env, g_game_events_cls, "gate", "()[Z");
        f_ge_i0 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outI0", "I");
        f_ge_i1 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outI1", "I");
        f_ge_i2 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outI2", "I");
        f_ge_list = (*env)->GetStaticFieldID(env, g_game_events_cls, "outList", "[I");
        f_ge_ents = (*env)->GetStaticFieldID(env, g_game_events_cls, "outEnts", "[I");
        f_ge_lines = (*env)->GetStaticFieldID(env, g_game_events_cls, "outLines", "[Ljava/lang/String;");
        f_ge_s1 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outS1", "Ljava/lang/String;");
        f_ge_f0 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outF0", "F");
        f_ge_f1 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outF1", "F");
        f_ge_d0 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outD0", "D");
        f_ge_d1 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outD1", "D");
        f_ge_d2 = (*env)->GetStaticFieldID(env, g_game_events_cls, "outD2", "D");
        f_ge_stacks = (*env)->GetStaticFieldID(env, g_game_events_cls, "outStacks", "[B");
        if (!m_ge_gate || !f_ge_i0 || !f_ge_i1 || !f_ge_i2 || !f_ge_f0 || !f_ge_f1 || !f_ge_d0 || !f_ge_d1 || !f_ge_d2 ||
            !f_ge_stacks || !f_ge_list || !f_ge_ents || !f_ge_lines || !f_ge_s1) {
            fj_check(env, "GameEvents");
            m_ev_fire_ex = NULL;
        }
    } else {
        (*env)->ExceptionClear(env);          /* an older jar: the game events stay the engine's alone */
        m_ev_fire_ex = NULL;
    }
    for (int t = 0; t < MOD_EV_COUNT; t++) mods_listen_forge(t, MOD_PRIO_NORMAL, 1, forge_event, NULL);
    if (m_ev_fire_ex) gate_refresh(env);
}

/* ------------------------------------------------------------------ slopcraft.forge.client.Models: textures, models
 * The Forge layer is a ModModelHooks front end (mods_models.c): model.c calls these while it stitches and bakes. */

static jclass g_models_cls;
static jmethodID m_md_sprites, m_md_atlas, m_md_bake, m_md_resolve, m_md_resolve_many;

static void md_call(jmethodID m, const char *what) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_models_cls) return;
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_models_cls, m);
    fj_check(env, what);
    mods_unlock();
}
static void md_sprites(void *ctx) { (void)ctx; md_call(m_md_sprites, "Models.sprites"); }
static void md_atlas(void *ctx) { (void)ctx; md_call(m_md_atlas, "Models.atlas"); }
static void md_bake(void *ctx) { (void)ctx; md_call(m_md_bake, "Models.bake"); }

static void md_resolve(void *ctx, World *w, int x, int y, int z) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !g_models_cls) return;
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_models_cls, m_md_resolve, w->dimension, x, y, z);
    fj_check(env, "Models.resolve");
    mods_unlock();
}

/* every position of a chunk that arrived, or around a block that changed: one crossing (Models.resolveMany) */
static void md_resolve_many(void *ctx, World *w, const int *xyz, int n) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !g_models_cls || n <= 0) return;
    if (!m_md_resolve_many) {
        for (int i = 0; i < n; i++) md_resolve(ctx, w, xyz[i * 3], xyz[i * 3 + 1], xyz[i * 3 + 2]);
        return;
    }
    jintArray a = (*env)->NewIntArray(env, n * 3);
    if (!a) { fj_check(env, "Models.resolveMany"); return; }
    (*env)->SetIntArrayRegion(env, a, 0, n * 3, (const jint *)xyz);
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_models_cls, m_md_resolve_many, w->dimension, a);
    fj_check(env, "Models.resolveMany");
    mods_unlock();
    (*env)->DeleteLocalRef(env, a);
}

static void JNICALL n_md_sprite(JNIEnv *env, jclass c, jstring name, jint w, jint h, jint frames, jint frametime, jbyteArray px) {
    char n[128];
    (void)c;
    fj_cstr(env, name, n, sizeof n);
    if (!px) { mods_models_sprite(n, 0, 0, 0, 0, NULL); return; }
    jsize len = (*env)->GetArrayLength(env, px);
    if (len < (jsize)w * h * 4 * (frames > 0 ? frames : 1)) { mods_models_sprite(n, 0, 0, 0, 0, NULL); return; }
    jbyte *b = (*env)->GetByteArrayElements(env, px, NULL);
    mods_models_sprite(n, w, h, frames, frametime, (const uint8_t *)b);
    (*env)->ReleaseByteArrayElements(env, px, b, JNI_ABORT);
}

static jintArray JNICALL n_md_rect(JNIEnv *env, jclass c, jstring name) {
    char n[128];
    (void)c;
    fj_cstr(env, name, n, sizeof n);
    int i = models_find_sprite(n);
    const Sprite *s = i >= 0 ? models_sprite(i) : NULL;
    if (!s) return NULL;
    jint v[6] = {s->x, s->y, s->w, s->h, g_block_atlas.width, g_block_atlas.height};
    jintArray a = (*env)->NewIntArray(env, 6);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 6, v);
    return a;
}

/* a colour handler's answer at bake time (Models.tints) */
static void JNICALL n_md_block_tint(JNIEnv *env, jclass c, jint block, jint meta, jint tint, jint color) {
    (void)env; (void)c;
    mods_models_block_tint(block, meta, tint, color);
}

/* a mod's colour handler on a block (kind 0) or item (1), one of vanilla's included: the engine asks it there in
 * place of vanilla's own (BlockColors / ItemColors' map, Models.blockTints); positional: a block's is asked per
 * position (its tint index 0, as vanilla's models use, Models.resolveMany) */
static void JNICALL n_md_color_handler(JNIEnv *env, jclass c, jint kind, jint id, jboolean positional) {
    (void)env; (void)c;
    mods_models_color_handler(kind, id, MODS_COLOR_FORGE);
    if (kind == 0 && positional) mods_models_block_positional(id);
}

/* ItemColors' vanilla handlers (ItemColors.init) as the Forge layer's map holds them: the engine's own colour for the
 * stack (render_colors.c item_stack_color_vanilla), -1 untinted, whoever has the item's colour now */
static jint JNICALL n_md_vanilla_item_color(JNIEnv *env, jclass c, jint item, jint damage, jbyteArray tag, jint tint) {
    ItemStack st;
    (void)c;
    memset(&st, 0, sizeof st);
    st.id = item;
    st.count = 1;
    st.damage = damage;
    if (tag) {
        size_t n;
        uint8_t *d = bytes_of(env, tag, &n);
        if (n) st.tag = nbt_parse(d, n);
        free(d);
    }
    int r = item_stack_color_vanilla(&st, tint);
    nbt_free(st.tag);
    return r;
}

static void JNICALL n_md_position_tints(JNIEnv *env, jclass c, jint x, jint y, jint z, jintArray tints) {
    jint v[4] = {-1, -1, -1, -1};
    int32_t t[4];
    (void)c;
    if (tints) (*env)->GetIntArrayRegion(env, tints, 0, 4, v);
    for (int i = 0; i < 4; i++) t[i] = v[i];
    mods_models_position_tints(x, y, z, t);
}

/* the tints of n positions whose model is their state's own (Models.resolveMany): x, y, z and 4 tints each */
static void JNICALL n_md_position_tints_only(JNIEnv *env, jclass c, jintArray xyz, jintArray tints, jint n) {
    (void)c;
    if (n <= 0 || !xyz || !tints || (*env)->GetArrayLength(env, xyz) < n * 3 || (*env)->GetArrayLength(env, tints) < n * 4) return;
    jint *p = (*env)->GetIntArrayElements(env, xyz, NULL);
    jint *t = (*env)->GetIntArrayElements(env, tints, NULL);
    if (p && t) mods_models_position_tints_only(n, (const int *)p, (const int32_t *)t);
    if (p) (*env)->ReleaseIntArrayElements(env, xyz, p, JNI_ABORT);
    if (t) (*env)->ReleaseIntArrayElements(env, tints, t, JNI_ABORT);
}

static void JNICALL n_md_item_builtin(JNIEnv *env, jclass c, jint item, jint damage) {
    (void)env; (void)c;
    mods_models_item_builtin(item, damage);
}

static void JNICALL n_md_item_tint(JNIEnv *env, jclass c, jint item, jint damage, jint tint, jint color) {
    (void)env; (void)c;
    mods_models_item_tint(item, damage, tint, color);
}

static jint JNICALL n_md_find(JNIEnv *env, jclass c, jstring name) {
    char n[128];
    (void)c;
    fj_cstr(env, name, n, sizeof n);
    return models_find_sprite(n);
}

static float *floats_of(JNIEnv *env, jfloatArray a, jsize *n) {
    *n = a ? (*env)->GetArrayLength(env, a) : 0;
    float *f = xmalloc(*n > 0 ? (size_t)*n * sizeof(float) : sizeof(float));
    if (*n > 0) (*env)->GetFloatArrayRegion(env, a, 0, *n, f);
    return f;
}

static void JNICALL n_md_block_state(JNIEnv *env, jclass c, jint block, jint index, jfloatArray q, jint count, jboolean ao, jint particle) {
    jsize n;
    (void)c;
    float *f = floats_of(env, q, &n);
    if (n >= count * MODS_QUAD_FLOATS) mods_models_block_state(block, index, f, count, ao, particle);
    free(f);
}

static void JNICALL n_md_block_meta(JNIEnv *env, jclass c, jint block, jint meta, jint index, jboolean dynamic) {
    (void)env; (void)c;
    mods_models_block_meta(block, meta, index, dynamic);
}

static void JNICALL n_md_item(JNIEnv *env, jclass c, jint item, jint damage, jfloatArray q, jint count, jboolean gui3d, jint particle,
                              jfloatArray display, jbooleanArray has) {
    jsize n, dn;
    (void)c;
    float *f = floats_of(env, q, &n);
    float *d = floats_of(env, display, &dn);
    uint8_t hd[8] = {0};
    if (has && (*env)->GetArrayLength(env, has) >= 8) {
        jboolean hb[8];
        (*env)->GetBooleanArrayRegion(env, has, 0, 8, hb);
        for (int i = 0; i < 8; i++) hd[i] = hb[i] ? 1 : 0;
    }
    if (n >= count * MODS_QUAD_FLOATS && dn >= 72) mods_models_item(item, damage, f, count, gui3d, particle, d, hd);
    free(f);
    free(d);
}

static void JNICALL n_md_position(JNIEnv *env, jclass c, jint x, jint y, jint z, jfloatArray q, jint count, jboolean ao, jint particle) {
    jsize n;
    (void)c;
    float *f = floats_of(env, q, &n);
    if (n >= count * MODS_QUAD_FLOATS) mods_models_position(x, y, z, f, count, ao, particle);
    free(f);
}

static const JNINativeMethod g_models_natives[] = {
    NM("nSprite", "(Ljava/lang/String;IIII[B)V", n_md_sprite),
    NM("nSpriteRect", "(Ljava/lang/String;)[I", n_md_rect),
    NM("nFindSprite", "(Ljava/lang/String;)I", n_md_find),
    NM("nBlockTint", "(IIII)V", n_md_block_tint),
    NM("nItemTint", "(IIII)V", n_md_item_tint),
    NM("nColorHandler", "(IIZ)V", n_md_color_handler),
    NM("nVanillaItemColor", "(II[BI)I", n_md_vanilla_item_color),
    NM("nItemBuiltin", "(II)V", n_md_item_builtin),
    NM("nPositionTints", "(III[I)V", n_md_position_tints),
    NM("nPositionTintsOnly", "([I[II)V", n_md_position_tints_only),
    NM("nBlockState", "(II[FIZI)V", n_md_block_state),
    NM("nBlockMeta", "(IIIZ)V", n_md_block_meta),
    NM("nItem", "(II[FIZI[F[Z)V", n_md_item),
    NM("nPosition", "(III[FIZI)V", n_md_position),
};

static void install_models(JNIEnv *env) {
    ModModelHooks h;
    if (!register_on(env, "slopcraft/forge/client/Models", g_models_natives, (int)(sizeof g_models_natives / sizeof g_models_natives[0]), &g_models_cls)) return;
    m_md_sprites = (*env)->GetStaticMethodID(env, g_models_cls, "sprites", "()V");
    m_md_atlas = (*env)->GetStaticMethodID(env, g_models_cls, "atlas", "()V");
    m_md_bake = (*env)->GetStaticMethodID(env, g_models_cls, "bake", "()V");
    m_md_resolve = (*env)->GetStaticMethodID(env, g_models_cls, "resolve", "(IIII)V");
    if (!m_md_sprites || !m_md_atlas || !m_md_bake || !m_md_resolve) { fj_check(env, "Models"); g_models_cls = NULL; return; }
    m_md_resolve_many = (*env)->GetStaticMethodID(env, g_models_cls, "resolveMany", "(I[I)V");
    if (!m_md_resolve_many) (*env)->ExceptionClear(env);   /* an older shim: one position at a time */
    memset(&h, 0, sizeof h);
    h.sprites = md_sprites;
    h.atlas = md_atlas;
    h.bake = md_bake;
    h.resolve = md_resolve;
    h.resolve_many = md_resolve_many;
    mods_models_hooks(&h);
}

/* ------------------------------------------------------------------ slopcraft.forge.client.Draw: drawing passes
 * The Forge layer is a ModDrawHooks front end (mods_draw.c). A world pass comes back as a draw list in the engine's
 * op layout, copied here into the list the engine replays; the HUD pass comes back as GUI drawing (GuiOps), which is
 * replayed with the GUI code right away. */

static jclass g_draw_cls;
static jmethodID m_draw_pass;
static jmethodID m_draw_hud_mask;   /* Draw.hudCancelledMask: the HUD elements whose Pre a handler cancelled */
static jmethodID m_draw_boss_answers;   /* [forgegui] Draw.bossAnswers: each bar's BossInfo (cancelled, increment) */
extern unsigned g_forge_hud_cancel_mask;   /* mods.c */

/* render_tile.c g_mods_item_builtin_hook: a Forge item's TileEntityItemStackRenderer, recorded and replayed at the
 * matrix the engine set up for the item */
static jmethodID m_draw_item;

/* a Java recording {int[] ops, float[] f, String[] strings, ...} as an engine draw list */
static void list_from_java(JNIEnv *env, jobjectArray res, ModDrawList *l) {
    jintArray ja = (jintArray)(*env)->GetObjectArrayElement(env, res, 0);
    jfloatArray jf = (jfloatArray)(*env)->GetObjectArrayElement(env, res, 1);
    jobjectArray js = (jobjectArray)(*env)->GetObjectArrayElement(env, res, 2);
    jsize n = ja ? (*env)->GetArrayLength(env, ja) : 0, nf = jf ? (*env)->GetArrayLength(env, jf) : 0;
    jsize ns = js ? (*env)->GetArrayLength(env, js) : 0;
    /* the whole recording at once: a world full of Twilight Forest's fireflies records a few hundred thousand
     * floats a frame */
    if (n) (*env)->GetIntArrayRegion(env, ja, 0, n, (jint *)mods_draw_ops_append(l, n));
    if (nf) (*env)->GetFloatArrayRegion(env, jf, 0, nf, (jfloat *)mods_draw_floats_append(l, nf));
    for (jsize i = 0; i < ns; i++) {
        char buf[512];
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, js, i);
        fj_cstr(env, s, buf, sizeof buf);
        mods_draw_string(l, buf);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    if (ja) (*env)->DeleteLocalRef(env, ja);
    if (jf) (*env)->DeleteLocalRef(env, jf);
    if (js) (*env)->DeleteLocalRef(env, js);
}

static int item_builtin(const ItemStack *st, int slot) {
    JNIEnv *env = fj_get_env();
    const Item *it = item_by_id(st->id);
    ModDrawList l;
    if (!env || !g_draw_cls || !m_draw_item || !it || it->mod_handle <= 0) return 0;
    Nbt *c = stack_to_nbt(st, "");
    size_t len = 0;
    uint8_t *data = nbt_serialize(c, &len);
    nbt_free(c);
    jbyteArray b = (*env)->NewByteArray(env, (jsize)len);
    if (b && data) (*env)->SetByteArrayRegion(env, b, 0, (jsize)len, (const jbyte *)data);
    free(data);
    /* RenderItem.renderItem: the item is drawn textured, whatever the pass before it left switched off */
    glEnable(GL_TEXTURE_2D);
    mods_draw_session_open();
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_draw_cls, m_draw_item, b, slot);
    mods_unlock();
    if (b) (*env)->DeleteLocalRef(env, b);
    mods_draw_init(&l);
    if (!fj_check(env, "Draw.itemStack") && res) {
        list_from_java(env, res, &l);
        (*env)->DeleteLocalRef(env, res);
    }
    mods_draw_session_close(&l);
    mods_draw_free(&l);
    forge_gl_settle();
    return 1;
}

/* Boolean.booleanValue of a recording's flag, which the draw pass and the render hooks read every frame: the method
 * is looked up once (java.lang.Boolean is never unloaded, so its jmethodID stays valid) rather than with a FindClass
 * per call */
static jboolean jboolean_value(JNIEnv *env, jobject b) {
    static jmethodID bv;
    if (!bv) {
        jclass bc = (*env)->FindClass(env, "java/lang/Boolean");
        bv = bc ? (*env)->GetMethodID(env, bc, "booleanValue", "()Z") : NULL;
        if (bc) (*env)->DeleteLocalRef(env, bc);
        if (!bv) { (*env)->ExceptionClear(env); return JNI_FALSE; }
    }
    return (*env)->CallBooleanMethod(env, b, bv);
}

static void draw_pass(void *ctx, int pass, float partial, int width, int height, ModDrawList *out) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    (void)out;
    if (!env || !g_draw_cls) return;
    /* a world pass is replayed here, in a session the mod's own GL calls may split (GLBridge.flush); the HUD pass
     * records GUI drawing, replayed by forge_gui_replay the same way */
    mods_draw_session_open();
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_draw_cls, m_draw_pass, pass, partial, width, height);
    mods_unlock();
    if (fj_check(env, "Draw.pass") || !res) {
        mods_draw_session_close(NULL);
        forge_gui_replay_end();
        return;
    }
    jobject gui = (*env)->GetObjectArrayElement(env, res, 3);
    jboolean is_gui = JNI_FALSE;
    if (gui) {
        is_gui = jboolean_value(env, gui);
        (*env)->DeleteLocalRef(env, gui);
    }
    if (is_gui) {
        mods_draw_session_close(NULL);
        forge_gui_replay(env, res, 2);
    } else {
        /* the list's buffers are kept from one frame's pass to the next (on the client's thread only; a pass drawn
         * inside another one's replay has its own) rather than grown from nothing and freed again every frame */
        static ModDrawList kept;
        static int depth;
        ModDrawList own, *l = depth ? &own : &kept;
        if (depth) mods_draw_init(&own);
        else mods_draw_clear(&kept);
        depth++;
        list_from_java(env, res, l);
        mods_draw_session_close(l);
        depth--;
        if (l == &own) mods_draw_free(&own);
        forge_gl_settle();
    }
    (*env)->DeleteLocalRef(env, res);
    if (pass == MOD_PASS_HUD && m_draw_hud_mask) {
        /* GuiIngameForge's "if (pre(type)) return;": what the handlers cancelled this frame is left out of the next
         * frame's HUD (the pass runs after the engine's HUD, which it records its mods' drawing over) */
        jint mask = (*env)->CallStaticIntMethod(env, g_draw_cls, m_draw_hud_mask);
        if (!fj_check(env, "Draw.hudCancelledMask")) g_forge_hud_cancel_mask = (unsigned)mask;
    }
    if (pass == MOD_PASS_HUD && m_draw_boss_answers) {
        jintArray a = (jintArray)(*env)->CallStaticObjectMethod(env, g_draw_cls, m_draw_boss_answers);
        if (!fj_check(env, "Draw.bossAnswers") && a) {
            jint v[32];
            int iv[32];   /* jint is long in Java 8's win32 jni_md.h */
            int n = (*env)->GetArrayLength(env, a) / 2;
            if (n > 16) n = 16;
            if (n) (*env)->GetIntArrayRegion(env, a, 0, n * 2, v);
            for (int i = 0; i < n * 2; i++) iv[i] = (int)v[i];
            mods_boss_answers(iv, n);
        }
        if (a) (*env)->DeleteLocalRef(env, a);
    }
}

static jdoubleArray JNICALL n_view_pos(JNIEnv *env, jclass c, jfloat partial) {
    double v[3];
    (void)c;
    if (!g_game.player) return NULL;
    rw_view_pos(g_game.player, partial, &v[0], &v[1], &v[2]);
    jdoubleArray a = (*env)->NewDoubleArray(env, 3);
    if (a) (*env)->SetDoubleArrayRegion(env, a, 0, 3, v);
    return a;
}

static const JNINativeMethod g_draw_natives[] = {
    NM("nViewPos", "(F)[D", n_view_pos),
    NM("nGetFloat", "(I)[F", n_get_float),
};

/* ------------------------------------------------------------------ slopcraft.forge.client.GLBridge: a mod's own GL
 * LWJGL 2's GL classes - GL11 to GL45 and every extension's - are LWJGL's own Java in the shim, over natives this
 * file implements (forge_gl_natives.inc, generated by tools/gen/GenGlNatives.java): each casts the function pointer
 * LWJGL's ContextCapabilities looked up (org.lwjgl.opengl.GLContext.getFunctionAddress, which asks n_glb_address:
 * plat_gl_proc, the driver's entry point as the chunk renderer resolves its own) and calls the driver on the engine's
 * context. What GL11 - GL14 do that the engine's replay must see in order - the matrix stack, the state
 * GlStateManager has calls for, immediate mode, texture objects - is recorded instead (tools/gen/gen_gl11.py); the
 * rest - framebuffers, buffer objects, shaders, queries, the scissor and stencil tests, client arrays drawn with
 * glDrawArrays, glReadPixels, a texture's parameters ... - is the real call. They are registered the first time a
 * mod's GL is used once the context exists, on the game's thread (GLBridge.init). A 64-bit build only: LWJGL's long
 * arguments are both pointers and 64-bit integers, which only a 64-bit ABI passes alike.
 *
 * The first GL call a mod makes in a pass or an event saves the engine's state (n_glb_raw_begin), and the engine
 * puts it back when that pass or event is over (forge_gl_settle): the attributes, the client arrays, the projection
 * and texture matrices, and the bindings the attribute stack does not keep - the draw and read framebuffers, the
 * renderbuffer, the program, the vertex array and the buffers. */
#ifndef APIENTRY
#define APIENTRY
#endif
typedef struct { const char *cls, *name, *sig; void *fn; } ForgeGlNative;
#include "forge_gl_natives.inc"

#define SC_GL_FRAMEBUFFER 0x8D40
#define SC_GL_READ_FRAMEBUFFER 0x8CA8
#define SC_GL_DRAW_FRAMEBUFFER 0x8CA9
#define SC_GL_FRAMEBUFFER_BINDING 0x8CA6
#define SC_GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#define SC_GL_RENDERBUFFER 0x8D41
#define SC_GL_RENDERBUFFER_BINDING 0x8CA7
#define SC_GL_CURRENT_PROGRAM 0x8B8D
#define SC_GL_ARRAY_BUFFER 0x8892
#define SC_GL_ELEMENT_ARRAY_BUFFER 0x8893
#define SC_GL_ARRAY_BUFFER_BINDING 0x8894
#define SC_GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#define SC_GL_PIXEL_PACK_BUFFER 0x88EB
#define SC_GL_PIXEL_UNPACK_BUFFER 0x88EC
#define SC_GL_PIXEL_PACK_BUFFER_BINDING 0x88ED
#define SC_GL_PIXEL_UNPACK_BUFFER_BINDING 0x88EF
#define SC_GL_VERTEX_ARRAY_BINDING 0x85B5
#define SC_GL_TEXTURE0 0x84C0

typedef void (APIENTRY *ScGlBind)(GLenum target, GLuint name);
typedef void (APIENTRY *ScGlUse)(GLuint name);
static ScGlBind p_bind_fb, p_bind_buf, p_bind_rb;
static ScGlUse p_use_prog, p_bind_vao, p_active_tex;
static int g_gl_procs_done, g_gl_raw, g_fb_split;
static GLint g_raw_mode, g_raw_fbo, g_raw_read_fbo, g_raw_rb, g_raw_prog, g_raw_vao, g_raw_abuf, g_raw_ebuf, g_raw_pack, g_raw_unpack;
static GLfloat g_raw_proj[16], g_raw_tex[16];

static void gl_procs(void) {
    if (g_gl_procs_done) return;
    g_gl_procs_done = 1;
    /* each by the version or the extension string: GLX's glXGetProcAddressARB answers any name with a stub */
    const GlCaps *c = gl_caps();
    int v = c->version;
    int core_fb = v >= 30 || gl_has_extension("GL_ARB_framebuffer_object"), ext_fb = gl_has_extension("GL_EXT_framebuffer_object");
    p_bind_fb = (ScGlBind)(uintptr_t)gl_proc_checked(core_fb, "glBindFramebuffer", ext_fb, "glBindFramebufferEXT");
    /* separate read and draw framebuffers: GL 3.0 / ARB_framebuffer_object, or EXT_framebuffer_blit */
    g_fb_split = p_bind_fb && c->blit_framebuffer;
    p_bind_rb = (ScGlBind)(uintptr_t)gl_proc_checked(core_fb, "glBindRenderbuffer", ext_fb, "glBindRenderbufferEXT");
    p_bind_buf = (ScGlBind)(uintptr_t)gl_proc_checked(v >= 15, "glBindBuffer", c->vbo_arb, "glBindBufferARB");
    p_use_prog = (ScGlUse)(uintptr_t)gl_proc_checked(v >= 20, "glUseProgram", gl_has_extension("GL_ARB_shader_objects"),
                                                     "glUseProgramObjectARB");
    p_bind_vao = (ScGlUse)(uintptr_t)gl_proc_checked(v >= 30 || gl_has_extension("GL_ARB_vertex_array_object"),
                                                     "glBindVertexArray", 0, NULL);
    p_active_tex = (ScGlUse)(uintptr_t)gl_proc_checked(v >= 13, "glActiveTexture", c->multitexture, "glActiveTextureARB");
}

static int gl_client_thread(void) { return !g_server.thread || !net_thread_is_current(g_server.thread); }

static void JNICALL n_glb_raw_begin(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    if (g_gl_raw || !gl_client_thread()) return;
    g_gl_raw = 1;
    gl_procs();
    glGetIntegerv(GL_MATRIX_MODE, &g_raw_mode);
    if (p_bind_fb) {
        glGetIntegerv(SC_GL_FRAMEBUFFER_BINDING, &g_raw_fbo);
        g_raw_read_fbo = g_raw_fbo;
        if (g_fb_split) glGetIntegerv(SC_GL_READ_FRAMEBUFFER_BINDING, &g_raw_read_fbo);
    }
    if (p_bind_rb) glGetIntegerv(SC_GL_RENDERBUFFER_BINDING, &g_raw_rb);
    if (p_use_prog) glGetIntegerv(SC_GL_CURRENT_PROGRAM, &g_raw_prog);
    if (p_bind_vao) glGetIntegerv(SC_GL_VERTEX_ARRAY_BINDING, &g_raw_vao);
    if (p_bind_buf) {
        glGetIntegerv(SC_GL_ARRAY_BUFFER_BINDING, &g_raw_abuf);
        glGetIntegerv(SC_GL_ELEMENT_ARRAY_BUFFER_BINDING, &g_raw_ebuf);
        glGetIntegerv(SC_GL_PIXEL_PACK_BUFFER_BINDING, &g_raw_pack);
        glGetIntegerv(SC_GL_PIXEL_UNPACK_BUFFER_BINDING, &g_raw_unpack);
    }
    glGetFloatv(GL_PROJECTION_MATRIX, g_raw_proj);
    glGetFloatv(GL_TEXTURE_MATRIX, g_raw_tex);
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glMatrixMode((GLenum)g_raw_mode);
    gl_debug_check("the engine's GL before a Forge mod's raw GL");   /* SC_GLDEBUG: what the drain would hide */
    while (glGetError() != GL_NO_ERROR) {}
}

void forge_gl_settle(void) {
    if (!g_gl_raw || !gl_client_thread()) return;
    g_gl_raw = 0;
    if (p_bind_fb) {
        if (g_fb_split) {
            p_bind_fb(SC_GL_DRAW_FRAMEBUFFER, (GLuint)g_raw_fbo);
            p_bind_fb(SC_GL_READ_FRAMEBUFFER, (GLuint)g_raw_read_fbo);
        } else p_bind_fb(SC_GL_FRAMEBUFFER, (GLuint)g_raw_fbo);
    }
    if (p_bind_rb) p_bind_rb(SC_GL_RENDERBUFFER, (GLuint)g_raw_rb);
    if (p_use_prog) p_use_prog((GLuint)g_raw_prog);
    if (p_bind_vao) p_bind_vao((GLuint)g_raw_vao);
    if (p_bind_buf) {
        p_bind_buf(SC_GL_ARRAY_BUFFER, (GLuint)g_raw_abuf);
        p_bind_buf(SC_GL_ELEMENT_ARRAY_BUFFER, (GLuint)g_raw_ebuf);
        p_bind_buf(SC_GL_PIXEL_PACK_BUFFER, (GLuint)g_raw_pack);
        p_bind_buf(SC_GL_PIXEL_UNPACK_BUFFER, (GLuint)g_raw_unpack);
    }
    glPopClientAttrib();
    glPopAttrib();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(g_raw_proj);
    glMatrixMode(GL_TEXTURE);
    glLoadMatrixf(g_raw_tex);
    glMatrixMode((GLenum)g_raw_mode);
    gl_debug_check("a Forge mod's raw GL");
    while (glGetError() != GL_NO_ERROR) {}
}

static jboolean JNICALL n_glb_available(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    return gl_client_thread() && !plat_is_headless() && sizeof(void *) == 8 ? JNI_TRUE : JNI_FALSE;
}

/* GLBridge.nAddress: a GL function's entry point on the engine's context, 0 for none */
static jlong JNICALL n_glb_address(JNIEnv *env, jclass c, jstring name) {
    char n[128];
    (void)c;
    if (!name || !gl_client_thread()) return 0;
    fj_cstr(env, name, n, sizeof n);
    return (jlong)(intptr_t)plat_gl_proc(n);
}

/* ---- the natives of LWJGL's GL classes that are not one GL call over primitives, written as LWJGL's library has
 * them */

/* LWJGL's strings, as GL's array of them: count strings one after another in one buffer, each as long as its length
 * says (lengths given), or each ending in a NUL (no lengths). A heap array for a long list. */
static const char **gl_string_list(const char *p, int count, const GLint *lengths, const char **stack, int cap) {
    const char **list = count <= cap ? stack : xmalloc(sizeof *list * (size_t)count);
    for (int i = 0; i < count; i++) {
        list[i] = p;
        p += lengths ? (size_t)(lengths[i] < 0 ? 0 : lengths[i]) : strlen(p) + 1;
    }
    return list;
}
#define GL_STRINGS(var, ptr, count, lengths) \
    const char *var##_stack[32]; \
    const char **var = gl_string_list((const char *)(intptr_t)(ptr), (count), (lengths), var##_stack, 32)
#define GL_STRINGS_FREE(var) do { if (var != var##_stack) free((void *)var); } while (0)

typedef void (APIENTRY *GlShaderSourceFn)(GLuint, GLsizei, const char *const *, const GLint *);

/* glShaderSource(shader, string): the one string and its length, each through a pointer */
static void JNICALL n_gl_shader_source(JNIEnv *env, jclass c, jint shader, jint count, jlong string, jint length, jlong fp) {
    const char *s = (const char *)(intptr_t)string;
    GLint len = length;
    (void)env; (void)c;
    ((GlShaderSourceFn)(intptr_t)fp)((GLuint)shader, (GLsizei)count, &s, &len);
}

/* glShaderSource(shader, strings[]): the strings one after another, with their lengths */
static void JNICALL n_gl_shader_source3(JNIEnv *env, jclass c, jint shader, jint count, jlong strings, jlong lengths, jlong fp) {
    (void)env; (void)c;
    if (count <= 0) return;
    GL_STRINGS(list, strings, count, (const GLint *)(intptr_t)lengths);
    ((GlShaderSourceFn)(intptr_t)fp)((GLuint)shader, (GLsizei)count, list, (const GLint *)(intptr_t)lengths);
    GL_STRINGS_FREE(list);
}

/* glTransformFeedbackVaryings(program, varyings[], bufferMode): NUL-terminated names one after another */
static void JNICALL n_gl_transform_feedback_varyings(JNIEnv *env, jclass c, jint program, jint count, jlong varyings, jint mode, jlong fp) {
    (void)env; (void)c;
    if (count <= 0) return;
    GL_STRINGS(list, varyings, count, NULL);
    ((void (APIENTRY *)(GLuint, GLsizei, const char *const *, GLenum))(intptr_t)fp)((GLuint)program, (GLsizei)count, list, (GLenum)mode);
    GL_STRINGS_FREE(list);
}

/* glGetUniformIndices(program, names[], indices) */
static void JNICALL n_gl_get_uniform_indices(JNIEnv *env, jclass c, jint program, jint count, jlong names, jlong indices, jlong fp) {
    (void)env; (void)c;
    if (count <= 0) return;
    GL_STRINGS(list, names, count, NULL);
    ((void (APIENTRY *)(GLuint, GLsizei, const char *const *, GLuint *))(intptr_t)fp)((GLuint)program, (GLsizei)count, list, (GLuint *)(intptr_t)indices);
    GL_STRINGS_FREE(list);
}

typedef GLuint (APIENTRY *GlCreateShaderProgramvFn)(GLenum, GLsizei, const char *const *);

/* glCreateShaderProgramv(type, string): the one string through a pointer */
static jint JNICALL n_gl_create_shader_programv(JNIEnv *env, jclass c, jint type, jint count, jlong string, jlong fp) {
    const char *s = (const char *)(intptr_t)string;
    (void)env; (void)c;
    return (jint)((GlCreateShaderProgramvFn)(intptr_t)fp)((GLenum)type, (GLsizei)count, &s);
}

/* glCreateShaderProgramv(type, strings[]): NUL-terminated strings one after another */
static jint JNICALL n_gl_create_shader_programv2(JNIEnv *env, jclass c, jint type, jint count, jlong strings, jlong fp) {
    GLuint p;
    (void)env; (void)c;
    if (count <= 0) return 0;
    GL_STRINGS(list, strings, count, NULL);
    p = ((GlCreateShaderProgramvFn)(intptr_t)fp)((GLenum)type, (GLsizei)count, list);
    GL_STRINGS_FREE(list);
    return (jint)p;
}

/* GL41.nglCreateShaderProgramv3(type, count, ByteBuffer[] strings, function): the strings' memory (each a direct,
 * NUL-terminated buffer, as LWJGL's Java makes them) as GL's array of them */
static jint JNICALL n_gl_create_shader_programv3(JNIEnv *env, jclass c, jint type, jint count, jobjectArray strings, jlong fp) {
    const char *stack[32], **list;
    jint n = count;
    GLuint p;
    (void)c;
    if (!strings || n <= 0) return 0;
    list = n <= 32 ? stack : xmalloc(sizeof *list * (size_t)n);
    for (jint i = 0; i < n; i++) {
        jobject b = (*env)->GetObjectArrayElement(env, strings, i);
        list[i] = b ? (const char *)(*env)->GetDirectBufferAddress(env, b) : "";
        if (b) (*env)->DeleteLocalRef(env, b);
    }
    p = ((GlCreateShaderProgramvFn)(intptr_t)fp)((GLenum)type, (GLsizei)n, list);
    if (list != stack) free((void *)list);
    return (jint)p;
}

/* glCompileShaderIncludeARB(shader, paths[], lengths): the paths one after another, with their lengths (or each
 * ending in a NUL where there are none) */
static void JNICALL n_gl_compile_shader_include(JNIEnv *env, jclass c, jint shader, jint count, jlong path, jlong length, jlong fp) {
    (void)env; (void)c;
    if (count <= 0) return;
    GL_STRINGS(list, path, count, (const GLint *)(intptr_t)length);
    ((void (APIENTRY *)(GLuint, GLsizei, const char *const *, const GLint *))(intptr_t)fp)((GLuint)shader, (GLsizei)count, list, (const GLint *)(intptr_t)length);
    GL_STRINGS_FREE(list);
}

/* CallbackUtil: a debug callback's handler as a global reference (the userParam GL hands back), and the C
 * functions GL calls with a message (ARB_debug_output, AMD_debug_output, KHR_debug), which call the handler's
 * handleMessage on whatever thread the driver calls from */
static jlong JNICALL n_cb_create_global_ref(JNIEnv *env, jclass c, jobject o) {
    (void)c;
    return o ? (jlong)(intptr_t)(*env)->NewGlobalRef(env, o) : 0;
}

static void JNICALL n_cb_delete_global_ref(JNIEnv *env, jclass c, jlong ref) {
    (void)c;
    if (ref) (*env)->DeleteGlobalRef(env, (jobject)(intptr_t)ref);
}

static void debug_message(const char *handler, const char *sig, int amd, GLenum a, GLenum b, GLuint id, GLenum severity,
                          const char *message, const void *user) {
    JNIEnv *env = fj_get_env();
    jobject h = (jobject)(uintptr_t)user;
    if (!env || !h) return;
    jclass k = (*env)->FindClass(env, handler);
    jmethodID m = k ? (*env)->GetMethodID(env, k, "handleMessage", sig) : NULL;
    jstring s = (*env)->NewStringUTF(env, message ? message : "");
    if (m && s) {
        if (amd) (*env)->CallVoidMethod(env, h, m, (jint)id, (jint)a, (jint)severity, s);
        else (*env)->CallVoidMethod(env, h, m, (jint)a, (jint)b, (jint)id, (jint)severity, s);
    }
    fj_check(env, "a GL debug callback");
    if (s) (*env)->DeleteLocalRef(env, s);
    if (k) (*env)->DeleteLocalRef(env, k);
}

static void APIENTRY debug_arb(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const char *message, const void *user) {
    (void)length;
    debug_message("org/lwjgl/opengl/ARBDebugOutputCallback$Handler", "(IIIILjava/lang/String;)V", 0, source, type, id, severity, message, user);
}

static void APIENTRY debug_khr(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const char *message, const void *user) {
    (void)length;
    debug_message("org/lwjgl/opengl/KHRDebugCallback$Handler", "(IIIILjava/lang/String;)V", 0, source, type, id, severity, message, user);
}

static void APIENTRY debug_amd(GLuint id, GLenum category, GLenum severity, GLsizei length, const char *message, void *user) {
    (void)length;
    debug_message("org/lwjgl/opengl/AMDDebugOutputCallback$Handler", "(IIILjava/lang/String;)V", 1, category, 0, id, severity, message, user);
}

static jlong JNICALL n_cb_arb(JNIEnv *env, jclass c) { (void)env; (void)c; return (jlong)(intptr_t)debug_arb; }
static jlong JNICALL n_cb_amd(JNIEnv *env, jclass c) { (void)env; (void)c; return (jlong)(intptr_t)debug_amd; }
static jlong JNICALL n_cb_khr(JNIEnv *env, jclass c) { (void)env; (void)c; return (jlong)(intptr_t)debug_khr; }

/* r4 ---- the natives LWJGL's library writes by hand that hand back memory or reach the window system
 *
 * INTELMapTexture.nglMapTexture2DINTEL(texture, level, length, access, stride, layout, old_buffer, function): the
 * texture's memory as a direct buffer of length bytes - the old buffer again when it is the same memory - as LWJGL's
 * buffer mappings are. */
static jobject JNICALL n_gl_map_texture_intel(JNIEnv *env, jclass c, jint texture, jint level, jlong length, jint access,
                                              jlong stride, jlong layout, jobject old, jlong fp) {
    (void)c;
    void *p = ((void *(APIENTRY *)(GLuint, GLint, GLbitfield, GLint *, GLenum *))(intptr_t)fp)(
        (GLuint)texture, (GLint)level, (GLbitfield)access, (GLint *)(intptr_t)stride, (GLenum *)(intptr_t)layout);
    if (!p) return NULL;
    if (old && (*env)->GetDirectBufferAddress(env, old) == p && (*env)->GetDirectBufferCapacity(env, old) == length) return old;
    return (*env)->NewDirectByteBuffer(env, p, length);
}

/* NVVertexArrayRange.nglAllocateMemoryNV(size, readFrequency, writeFrequency, priority, result_size, function): the
 * window system's allocator (wglAllocateMemoryNV, glXAllocateMemoryNV: the function ContextCapabilities found under
 * the platform's name), its memory as a direct buffer of result_size bytes, or null */
static jobject JNICALL n_gl_allocate_memory_nv(JNIEnv *env, jclass c, jint size, jfloat rf, jfloat wf, jfloat pr, jlong result_size,
                                               jlong fp) {
    (void)c;
    void *p = ((void *(APIENTRY *)(GLsizei, GLfloat, GLfloat, GLfloat))(intptr_t)fp)((GLsizei)size, (GLfloat)rf, (GLfloat)wf, (GLfloat)pr);
    return p ? (*env)->NewDirectByteBuffer(env, p, result_size) : NULL;
}

/* NVVideoCaptureUtil (org.lwjgl.opengl, the layer's stand-in: its peer info is the engine's context's): the window
 * system's half of NV_video_capture, as LWJGL's library calls it - WGL_NV_video_capture on the context's device
 * context, GLX_NV_video_capture on its display. A context whose window system has none of it answers false and 0;
 * the extension's own check (LWJGL's IllegalStateException "NV_video_capture is not supported") comes first in Java. */
#ifdef _WIN32
/* wglGetCurrentDC looked up in opengl32.dll rather than linked, as the GLX half below looks up its function: only where
 * the program has loaded opengl32 (the WGL front end links it; the tty's gl_soft.c build, which has no WGL context and
 * no -lopengl32, answers NULL here and so has no NV_video_capture) */
static void *vc_target(void) {
    static HDC (WINAPI *cur)(void);
    if (!cur) {
        HMODULE gl = GetModuleHandleA("opengl32.dll");
        if (gl) { FARPROC p_ = GetProcAddress(gl, "wglGetCurrentDC"); memcpy(&cur, &p_, sizeof p_); }
    }
    return cur ? (void *)cur() : NULL;
}
#else
/* the program's own symbols (dlopen(NULL): POSIX's way to the libraries it was linked with) */
static void *vc_symbol(const char *name) {
    static void *self;
    if (!self) self = dlopen(NULL, RTLD_LAZY);
    return self ? dlsym(self, name) : NULL;
}
static void *vc_target(void) {
    static void *(*cur)(void);
    if (!cur) *(void **)&cur = vc_symbol("glXGetCurrentDisplay");   /* only where the context is GLX's */
    return cur ? cur() : NULL;
}
#endif

static jboolean JNICALL n_vc_bind(JNIEnv *env, jclass c, jobject peer, jint slot, jlong device) {
    (void)env; (void)c; (void)peer;
    void *t = vc_target(), *f;
#ifdef _WIN32
    if (!t || !(f = plat_gl_proc("wglBindVideoCaptureDeviceNV"))) return JNI_FALSE;
    return ((BOOL (WINAPI *)(UINT, HANDLE))(uintptr_t)f)((UINT)slot, (HANDLE)(intptr_t)device) ? JNI_TRUE : JNI_FALSE;
#else
    if (!t || !(f = plat_gl_proc("glXBindVideoCaptureDeviceNV"))) return JNI_FALSE;
    return ((int (*)(void *, unsigned int, unsigned long))(uintptr_t)f)(t, (unsigned int)slot, (unsigned long)device) == 0 ? JNI_TRUE : JNI_FALSE;
#endif
}

static jint JNICALL n_vc_enumerate(JNIEnv *env, jclass c, jobject peer, jobject devices, jint pos) {
    (void)c; (void)peer;
    void *t = vc_target(), *f;
    jlong *out = devices ? (jlong *)(*env)->GetDirectBufferAddress(env, devices) : NULL;
    if (out) out += pos;
#ifdef _WIN32
    if (!t || !(f = plat_gl_proc("wglEnumerateVideoCaptureDevicesNV"))) return 0;
    UINT n = ((UINT (WINAPI *)(HDC, HANDLE *))(uintptr_t)f)((HDC)t, NULL);
    if (!out || !n) return (jint)n;
    HANDLE *list = xcalloc(n, sizeof *list);
    n = ((UINT (WINAPI *)(HDC, HANDLE *))(uintptr_t)f)((HDC)t, list);
    for (UINT i = 0; i < n; i++) out[i] = (jlong)(intptr_t)list[i];
    free(list);
    return (jint)n;
#else
    void *xfree = vc_symbol("XFree");
    if (!t || !(f = plat_gl_proc("glXEnumerateVideoCaptureDevicesNV"))) return 0;
    int n = 0;
    unsigned long *list = ((unsigned long *(*)(void *, int, int *))(uintptr_t)f)(t, 0, &n);
    for (int i = 0; out && list && i < n; i++) out[i] = (jlong)list[i];
    if (list && xfree) ((int (*)(void *))(uintptr_t)xfree)(list);
    return (jint)n;
#endif
}

static jboolean JNICALL n_vc_lock(JNIEnv *env, jclass c, jobject peer, jlong device) {
    (void)env; (void)c; (void)peer;
    void *t = vc_target(), *f;
#ifdef _WIN32
    if (!t || !(f = plat_gl_proc("wglLockVideoCaptureDeviceNV"))) return JNI_FALSE;
    return ((BOOL (WINAPI *)(HDC, HANDLE))(uintptr_t)f)((HDC)t, (HANDLE)(intptr_t)device) ? JNI_TRUE : JNI_FALSE;
#else
    if (!t || !(f = plat_gl_proc("glXLockVideoCaptureDeviceNV"))) return JNI_FALSE;
    ((void (*)(void *, unsigned long))(uintptr_t)f)(t, (unsigned long)device);
    return JNI_TRUE;
#endif
}

static jboolean JNICALL n_vc_query(JNIEnv *env, jclass c, jobject peer, jlong device, jint attribute, jobject value, jint pos) {
    (void)c; (void)peer;
    void *t = vc_target(), *f;
    int *out = value ? (int *)(*env)->GetDirectBufferAddress(env, value) : NULL;
    if (!out) return JNI_FALSE;
    out += pos;
#ifdef _WIN32
    if (!t || !(f = plat_gl_proc("wglQueryVideoCaptureDeviceNV"))) return JNI_FALSE;
    return ((BOOL (WINAPI *)(HDC, HANDLE, int, int *))(uintptr_t)f)((HDC)t, (HANDLE)(intptr_t)device, (int)attribute, out) ? JNI_TRUE : JNI_FALSE;
#else
    if (!t || !(f = plat_gl_proc("glXQueryVideoCaptureDeviceNV"))) return JNI_FALSE;
    return ((int (*)(void *, unsigned long, int, int *))(uintptr_t)f)(t, (unsigned long)device, (int)attribute, out) == 0 ? JNI_TRUE : JNI_FALSE;
#endif
}

static jboolean JNICALL n_vc_release(JNIEnv *env, jclass c, jobject peer, jlong device) {
    (void)env; (void)c; (void)peer;
    void *t = vc_target(), *f;
#ifdef _WIN32
    if (!t || !(f = plat_gl_proc("wglReleaseVideoCaptureDeviceNV"))) return JNI_FALSE;
    return ((BOOL (WINAPI *)(HDC, HANDLE))(uintptr_t)f)((HDC)t, (HANDLE)(intptr_t)device) ? JNI_TRUE : JNI_FALSE;
#else
    if (!t || !(f = plat_gl_proc("glXReleaseVideoCaptureDeviceNV"))) return JNI_FALSE;
    ((void (*)(void *, unsigned long))(uintptr_t)f)(t, (unsigned long)device);
    return JNI_TRUE;
#endif
}

/* The block atlas written by a mod's own GL: the animated sprites keep a CPU copy of the atlas and send it a
 * rectangle per mip level (model.c), which would undo texels a mod put there. Every way the layer lets a mod write
 * texels of the engine's atlas tells model.c (models_atlas_foreign), which goes back to the per-sprite uploads until
 * the next atlas upload: a call that writes the texture bound on the active unit (the natives below, registered over
 * the generated ones) while the atlas is bound there; a DSA call on another unit's target; and any call that names
 * the atlas's GL texture, which a mod can only have from GLBridge.nTextureName (a framebuffer attachment, a copy). */
static void atlas_note_name(const char *n) {
    if (!strcmp(n, "minecraft:textures/atlas/blocks.png") || !strcmp(n, "textures/atlas/blocks.png") || !strcmp(n, "*blocks"))
        models_atlas_foreign();
}
static void atlas_note_bound(jint target) {
    GLint t = 0;
    if (target != GL_TEXTURE_2D || !g_block_atlas.gl_texture) return;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &t);
    if ((GLuint)t == g_block_atlas.gl_texture) models_atlas_foreign();
}
static void JNICALL n_atlas_w92(JNIEnv *env, jclass c, jint a0, jint a1, jint a2, jint a3, jint a4, jint a5, jint a6, jint a7, jlong a8, jlong a9) {
    atlas_note_bound(a0); gln_92(env, c, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9);
}
static void JNICALL n_atlas_w77(JNIEnv *env, jclass c, jint a0, jint a1, jint a2, jint a3, jint a4, jint a5, jint a6, jlong a7, jlong a8) {
    atlas_note_bound(a0); gln_77(env, c, a0, a1, a2, a3, a4, a5, a6, a7, a8);
}
static void JNICALL n_atlas_w20(JNIEnv *env, jclass c, jint a0, jint a1, jint a2, jint a3, jint a4, jint a5, jint a6, jint a7, jlong a8) {
    atlas_note_bound(a0); gln_20(env, c, a0, a1, a2, a3, a4, a5, a6, a7, a8);
}
static void JNICALL n_atlas_w18(JNIEnv *env, jclass c, jint a0, jlong a1) { atlas_note_bound(a0); gln_18(env, c, a0, a1); }
static void JNICALL n_atlas_w5(JNIEnv *env, jclass c, jint a0, jint a1, jint a2, jint a3, jint a4, jlong a5) {
    atlas_note_bound(a0); gln_5(env, c, a0, a1, a2, a3, a4, a5);
}
/* EXT_direct_state_access's MultiTex calls (texture unit, target, ...): the unit's binding is not looked up */
static void JNICALL n_atlas_m117(JNIEnv *env, jclass c, jint a0, jint a1, jint a2, jint a3, jint a4, jint a5, jint a6, jint a7, jint a8, jlong a9, jlong a10) {
    if (a1 == GL_TEXTURE_2D) models_atlas_foreign();
    gln_117(env, c, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10);
}
static void JNICALL n_atlas_m107(JNIEnv *env, jclass c, jint a0, jint a1, jint a2, jint a3, jint a4, jint a5, jint a6, jint a7, jint a8, jlong a9) {
    if (a1 == GL_TEXTURE_2D) models_atlas_foreign();
    gln_107(env, c, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9);
}
static void JNICALL n_atlas_m92(JNIEnv *env, jclass c, jint a0, jint a1, jint a2, jint a3, jint a4, jint a5, jint a6, jint a7, jlong a8, jlong a9) {
    if (a1 == GL_TEXTURE_2D) models_atlas_foreign();
    gln_92(env, c, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9);
}
static void JNICALL n_atlas_m6(JNIEnv *env, jclass c, jint a0, jint a1, jlong a2) {
    if (a1 == GL_TEXTURE_2D) models_atlas_foreign();
    gln_6(env, c, a0, a1, a2);
}

static const ForgeGlNative FORGE_GL_NATIVES_BY_HAND[] = {
    {"org/lwjgl/opengl/GL11", "nglTexImage2D", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/GL11", "nglTexImage2DBO", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/GL11", "nglTexSubImage2D", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/GL11", "nglTexSubImage2DBO", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/GL11", "nglCopyTexSubImage2D", "(IIIIIIIIJ)V", (void *)(uintptr_t)n_atlas_w20},
    {"org/lwjgl/opengl/GL11", "nglCopyTexImage2D", "(IIIIIIIIJ)V", (void *)(uintptr_t)n_atlas_w20},
    {"org/lwjgl/opengl/GL13", "nglCompressedTexImage2D", "(IIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w77},
    {"org/lwjgl/opengl/GL13", "nglCompressedTexImage2DBO", "(IIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w77},
    {"org/lwjgl/opengl/GL13", "nglCompressedTexSubImage2D", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/GL13", "nglCompressedTexSubImage2DBO", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/ARBTextureCompression", "nglCompressedTexImage2DARB", "(IIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w77},
    {"org/lwjgl/opengl/ARBTextureCompression", "nglCompressedTexImage2DARBBO", "(IIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w77},
    {"org/lwjgl/opengl/ARBTextureCompression", "nglCompressedTexSubImage2DARB", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/ARBTextureCompression", "nglCompressedTexSubImage2DARBBO", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_w92},
    {"org/lwjgl/opengl/GL30", "nglGenerateMipmap", "(IJ)V", (void *)(uintptr_t)n_atlas_w18},
    {"org/lwjgl/opengl/EXTFramebufferObject", "nglGenerateMipmapEXT", "(IJ)V", (void *)(uintptr_t)n_atlas_w18},
    {"org/lwjgl/opengl/GL42", "nglTexStorage2D", "(IIIIIJ)V", (void *)(uintptr_t)n_atlas_w5},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglMultiTexImage2DEXT", "(IIIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m117},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglMultiTexImage2DEXTBO", "(IIIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m117},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglMultiTexSubImage2DEXT", "(IIIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m117},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglMultiTexSubImage2DEXTBO", "(IIIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m117},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglCopyMultiTexImage2DEXT", "(IIIIIIIIIJ)V", (void *)(uintptr_t)n_atlas_m107},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglCopyMultiTexSubImage2DEXT", "(IIIIIIIIIJ)V", (void *)(uintptr_t)n_atlas_m107},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglCompressedMultiTexImage2DEXT", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m92},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglCompressedMultiTexImage2DEXTBO", "(IIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m92},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglCompressedMultiTexSubImage2DEXT", "(IIIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m117},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglCompressedMultiTexSubImage2DEXTBO", "(IIIIIIIIIJJ)V", (void *)(uintptr_t)n_atlas_m117},
    {"org/lwjgl/opengl/EXTDirectStateAccess", "nglGenerateMultiTexMipmapEXT", "(IIJ)V", (void *)(uintptr_t)n_atlas_m6},
    {"org/lwjgl/opengl/INTELMapTexture", "nglMapTexture2DINTEL", "(IIJIJJLjava/nio/ByteBuffer;J)Ljava/nio/ByteBuffer;", (void *)(uintptr_t)n_gl_map_texture_intel},
    {"org/lwjgl/opengl/NVVertexArrayRange", "nglAllocateMemoryNV", "(IFFFJJ)Ljava/nio/ByteBuffer;", (void *)(uintptr_t)n_gl_allocate_memory_nv},
    {"org/lwjgl/opengl/NVVideoCaptureUtil", "nglBindVideoCaptureDeviceNV", "(Ljava/nio/ByteBuffer;IJ)Z", (void *)(uintptr_t)n_vc_bind},
    {"org/lwjgl/opengl/NVVideoCaptureUtil", "nglEnumerateVideoCaptureDevicesNV", "(Ljava/nio/ByteBuffer;Ljava/nio/LongBuffer;I)I", (void *)(uintptr_t)n_vc_enumerate},
    {"org/lwjgl/opengl/NVVideoCaptureUtil", "nglLockVideoCaptureDeviceNV", "(Ljava/nio/ByteBuffer;J)Z", (void *)(uintptr_t)n_vc_lock},
    {"org/lwjgl/opengl/NVVideoCaptureUtil", "nglQueryVideoCaptureDeviceNV", "(Ljava/nio/ByteBuffer;JILjava/nio/IntBuffer;I)Z", (void *)(uintptr_t)n_vc_query},
    {"org/lwjgl/opengl/NVVideoCaptureUtil", "nglReleaseVideoCaptureDeviceNV", "(Ljava/nio/ByteBuffer;J)Z", (void *)(uintptr_t)n_vc_release},
    {"org/lwjgl/opengl/GL20", "nglShaderSource", "(IIJIJ)V", (void *)(uintptr_t)n_gl_shader_source},
    {"org/lwjgl/opengl/GL20", "nglShaderSource3", "(IIJJJ)V", (void *)(uintptr_t)n_gl_shader_source3},
    {"org/lwjgl/opengl/ARBShaderObjects", "nglShaderSourceARB", "(IIJIJ)V", (void *)(uintptr_t)n_gl_shader_source},
    {"org/lwjgl/opengl/ARBShaderObjects", "nglShaderSourceARB3", "(IIJJJ)V", (void *)(uintptr_t)n_gl_shader_source3},
    {"org/lwjgl/opengl/GL30", "nglTransformFeedbackVaryings", "(IIJIJ)V", (void *)(uintptr_t)n_gl_transform_feedback_varyings},
    {"org/lwjgl/opengl/EXTTransformFeedback", "nglTransformFeedbackVaryingsEXT", "(IIJIJ)V", (void *)(uintptr_t)n_gl_transform_feedback_varyings},
    {"org/lwjgl/opengl/GL31", "nglGetUniformIndices", "(IIJJJ)V", (void *)(uintptr_t)n_gl_get_uniform_indices},
    {"org/lwjgl/opengl/ARBUniformBufferObject", "nglGetUniformIndices", "(IIJJJ)V", (void *)(uintptr_t)n_gl_get_uniform_indices},
    {"org/lwjgl/opengl/GL41", "nglCreateShaderProgramv", "(IIJJ)I", (void *)(uintptr_t)n_gl_create_shader_programv},
    {"org/lwjgl/opengl/GL41", "nglCreateShaderProgramv2", "(IIJJ)I", (void *)(uintptr_t)n_gl_create_shader_programv2},
    {"org/lwjgl/opengl/GL41", "nglCreateShaderProgramv3", "(II[Ljava/nio/ByteBuffer;J)I", (void *)(uintptr_t)n_gl_create_shader_programv3},
    {"org/lwjgl/opengl/ARBSeparateShaderObjects", "nglCreateShaderProgramv", "(IIJJ)I", (void *)(uintptr_t)n_gl_create_shader_programv},
    {"org/lwjgl/opengl/ARBSeparateShaderObjects", "nglCreateShaderProgramv2", "(IIJJ)I", (void *)(uintptr_t)n_gl_create_shader_programv2},
    {"org/lwjgl/opengl/ARBSeparateShaderObjects", "nglCreateShaderProgramv3", "(II[Ljava/nio/ByteBuffer;J)I", (void *)(uintptr_t)n_gl_create_shader_programv3},
    {"org/lwjgl/opengl/ARBShadingLanguageInclude", "nglCompileShaderIncludeARB", "(IIJJJ)V", (void *)(uintptr_t)n_gl_compile_shader_include},
    {"org/lwjgl/opengl/ARBShadingLanguageInclude", "nglCompileShaderIncludeARB2", "(IIJJJ)V", (void *)(uintptr_t)n_gl_compile_shader_include},
    {"org/lwjgl/opengl/CallbackUtil", "ncreateGlobalRef", "(Ljava/lang/Object;)J", (void *)(uintptr_t)n_cb_create_global_ref},
    {"org/lwjgl/opengl/CallbackUtil", "deleteGlobalRef", "(J)V", (void *)(uintptr_t)n_cb_delete_global_ref},
    {"org/lwjgl/opengl/CallbackUtil", "getDebugOutputCallbackARB", "()J", (void *)(uintptr_t)n_cb_arb},
    {"org/lwjgl/opengl/CallbackUtil", "getDebugOutputCallbackAMD", "()J", (void *)(uintptr_t)n_cb_amd},
    {"org/lwjgl/opengl/CallbackUtil", "getDebugCallbackKHR", "()J", (void *)(uintptr_t)n_cb_khr},
};

/* each run of natives of one class registered on it: the classes LWJGL's jar has (a class missing from the shim is
 * passed over, and so is a native it does not declare) */
static int register_gl_natives(JNIEnv *env, const ForgeGlNative *t, int total) {
    int bound = 0;
    for (int i = 0; i < total; ) {
        const char *name = t[i].cls;
        int j = i;
        while (j < total && !strcmp(t[j].cls, name)) j++;
        jclass k = (*env)->FindClass(env, name);
        if (!k) { (*env)->ExceptionClear(env); i = j; continue; }
        for (; i < j; i++) {
            JNINativeMethod m = {(char *)t[i].name, (char *)t[i].sig, t[i].fn};
            if ((*env)->RegisterNatives(env, k, &m, 1) == JNI_OK) bound++;
            else (*env)->ExceptionClear(env);
        }
        (*env)->DeleteLocalRef(env, k);
    }
    return bound;
}

static jboolean JNICALL n_glb_register(JNIEnv *env, jclass cls) {
    int total = (int)(sizeof FORGE_GL_NATIVES / sizeof FORGE_GL_NATIVES[0]);
    int hand = (int)(sizeof FORGE_GL_NATIVES_BY_HAND / sizeof FORGE_GL_NATIVES_BY_HAND[0]);
    (void)cls;
    if (sizeof(void *) != 8) return JNI_FALSE;
    int bound = register_gl_natives(env, FORGE_GL_NATIVES, total);
    bound += register_gl_natives(env, FORGE_GL_NATIVES_BY_HAND, hand);
    log_info("forge: %d of %d LWJGL GL natives bound to the engine's context", bound, total + hand);
    return bound > 0 ? JNI_TRUE : JNI_FALSE;
}

static void JNICALL n_glb_gui_chunk(JNIEnv *env, jclass c, jobjectArray res) {
    (void)c;
    if (res) forge_gui_replay_chunk(env, res, 1);
}

static void JNICALL n_glb_world_chunk(JNIEnv *env, jclass c, jobjectArray res) {
    ModDrawList l;
    (void)c;
    if (!res) return;
    mods_draw_init(&l);
    list_from_java(env, res, &l);
    mods_draw_session_chunk(&l);
    mods_draw_free(&l);
}

static void JNICALL n_glb_capability(JNIEnv *env, jclass c, jint cap, jboolean on) {
    (void)env; (void)c;
    if (on) glEnable((GLenum)cap);
    else glDisable((GLenum)cap);
}

/* GLBridge.nClear: glClear outside a drawing pass (a framebuffer a mod clears as it makes it) */
static void JNICALL n_glb_clear(JNIEnv *env, jclass c, jint mask) {
    (void)env; (void)c;
    glClear((GLbitfield)mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_ACCUM_BUFFER_BIT));
}

static void JNICALL n_glb_settle(JNIEnv *env, jclass c) { (void)env; (void)c; forge_gl_settle(); }

/* GLBridge.nListBegin / nListEnd / nListDelete: a mod's own GL calls while it compiles a display list (Draw.newList)
 * go into a GL display list of their own, which GL fills as it fills any - what it compiles kept, what it does not
 * (a query, a buffer's data, a framebuffer's binding) done now - and the recording calls in their place
 * (MOD_OP_CALL_GL_LIST) */
static jint JNICALL n_glb_list_begin(JNIEnv *env, jclass c) {
    GLuint id;
    (void)env; (void)c;
    if (!gl_client_thread()) return 0;
    id = glGenLists(1);
    if (id) glNewList(id, GL_COMPILE);
    return (jint)id;
}
static void JNICALL n_glb_list_end(JNIEnv *env, jclass c) { (void)env; (void)c; if (gl_client_thread()) glEndList(); }
static void JNICALL n_glb_list_delete(JNIEnv *env, jclass c, jint id) {
    (void)env; (void)c;
    if (id > 0 && gl_client_thread()) glDeleteLists((GLuint)id, 1);
}
/* the replay is about to run such a list: the engine's state saved as for any of a mod's own GL calls */
static void raw_hook(void) { n_glb_raw_begin(NULL, NULL); }

/* GLBridge.nTexture: the texture a mod has bound on a unit, bound in the driver before one of its own GL calls (the
 * texture a glTexParameteri, a glCopyTexSubImage2D or a glGenerateMipmap works on); "" is texture 0 */
static void JNICALL n_glb_texture(JNIEnv *env, jclass c, jint unit, jstring name) {
    char n[320];
    (void)c;
    if (!name || !gl_client_thread()) return;
    gl_procs();
    if (unit != 0 && !p_active_tex) return;
    if (p_active_tex) p_active_tex((GLenum)(SC_GL_TEXTURE0 + unit));
    fj_cstr(env, name, n, sizeof n);
    if (n[0]) mods_texture_bind(n);
    else glBindTexture(GL_TEXTURE_2D, 0);
}

/* GLBridge.nTextureName: the GL texture of a texture name (an engine texture of the mod's: made, empty, if there is
 * none yet), for a call that names a texture - glFramebufferTexture2D's */
static jint JNICALL n_glb_texture_name(JNIEnv *env, jclass c, jstring name) {
    char n[320];
    (void)c;
    if (!name || !gl_client_thread()) return 0;
    fj_cstr(env, name, n, sizeof n);
    if (n[0]) atlas_note_name(n);
    return n[0] ? (jint)mods_texture_gl(n) : 0;
}

/* GLBridge.nEngineFramebuffer: the framebuffer the engine draws the frame into */
static jint JNICALL n_glb_engine_framebuffer(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    if (!gl_client_thread()) return 0;
    return (jint)mods_frame_framebuffer();
}

static const JNINativeMethod g_glb_natives[] = {
    NM("nSettle", "()V", n_glb_settle),
    NM("nAvailable", "()Z", n_glb_available),
    NM("nRegister", "()Z", n_glb_register),
    NM("nRawBegin", "()V", n_glb_raw_begin),
    NM("nGuiChunk", "([Ljava/lang/Object;)V", n_glb_gui_chunk),
    NM("nWorldChunk", "([Ljava/lang/Object;)V", n_glb_world_chunk),
    NM("nCapability", "(IZ)V", n_glb_capability),
    NM("nClear", "(I)V", n_glb_clear),
    NM("nAddress", "(Ljava/lang/String;)J", n_glb_address),
    NM("nTexture", "(ILjava/lang/String;)V", n_glb_texture),
    NM("nTextureName", "(Ljava/lang/String;)I", n_glb_texture_name),
    NM("nEngineFramebuffer", "()I", n_glb_engine_framebuffer),
    NM("nListBegin", "()I", n_glb_list_begin),
    NM("nListEnd", "()V", n_glb_list_end),
    NM("nListDelete", "(I)V", n_glb_list_delete),
};

/* ------------------------------------------------------------------ slopcraft.forge.client.RenderHooks: Forge around
 * the engine's own drawing of its players and vanilla's mobs (render_mobs.h g_rm_render_event_hook, g_rm_layers_hook,
 * g_rm_hand_hook): RenderPlayerEvent and RenderLivingEvent before and after, the layers a mod added to the renderer of
 * the kind, RenderHandEvent and RenderSpecificHandEvent. Each is asked of Java only while it can do anything - an
 * event with a handler, a kind with a layer of a mod's - which RenderHooks.gate tells once a frame. What the Java
 * side draws comes back as a recording, replayed at once where the engine asked (the matrix it has there). */
static jclass g_rh_cls;
static jmethodID m_rh_gate, m_rh_event, m_rh_layers, m_rh_hand;
static int g_rh_flags;
static unsigned char g_rh_kinds[4096 / 8];      /* EntityList ids whose vanilla renderer has a mod's layer */
enum { RH_PLAYER_EVENTS = 1, RH_LIVING_EVENTS = 2, RH_HAND_EVENT = 4, RH_SPECIFIC_HAND_EVENT = 8, RH_PLAYER_LAYERS = 16 };

/* replays what the Java side drew, in the session opened before it was called; non-zero when it cancelled */
static int rh_replay(JNIEnv *env, jobjectArray res) {
    ModDrawList l;
    int cancelled = 0;
    mods_draw_init(&l);
    if (res) {
        list_from_java(env, res, &l);
        jobject b = (*env)->GetObjectArrayElement(env, res, 3);
        if (b) {
            cancelled = jboolean_value(env, b) != JNI_FALSE;
            (*env)->DeleteLocalRef(env, b);
        }
        (*env)->DeleteLocalRef(env, res);
    }
    mods_draw_session_close(&l);
    mods_draw_free(&l);
    forge_gl_settle();
    return cancelled;
}

static int rh_event(Entity *e, int player, int phase, double x, double y, double z, float partial) {
    JNIEnv *env;
    if (!(g_rh_flags & (player ? RH_PLAYER_EVENTS : RH_LIVING_EVENTS)) || !e || e->world != g_game.world) return 0;
    if (!(env = fj_get_env()) || !g_rh_cls) return 0;
    mods_draw_session_open();
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_rh_cls, m_rh_event, e->id, player ? JNI_TRUE : JNI_FALSE,
                                                                    phase, x, y, z, partial);
    mods_unlock();
    if (fj_check(env, "RenderHooks.event")) res = NULL;
    return rh_replay(env, res);
}

static void rh_layers(Entity *e, float limb_swing, float limb_amount, float partial, float age, float head_yaw, float head_pitch,
                      float scale) {
    JNIEnv *env;
    int id = e && e->type ? e->type->legacy_id : -1;
    if (!e || e->world != g_game.world) return;
    if (e->kind == ENT_PLAYER ? !(g_rh_flags & RH_PLAYER_LAYERS)
                              : id < 0 || id >= 4096 || !(g_rh_kinds[id >> 3] & 1 << (id & 7))) return;
    if (!(env = fj_get_env()) || !g_rh_cls) return;
    mods_draw_session_open();
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_rh_cls, m_rh_layers, e->id, limb_swing, limb_amount,
                                                                    partial, age, head_yaw, head_pitch, scale);
    mods_unlock();
    if (fj_check(env, "RenderHooks.layers")) res = NULL;
    rh_replay(env, res);
}

static int rh_hand(int hand, float partial, float pitch, float swing, float equip, const ItemStack *stack) {
    JNIEnv *env;
    jbyteArray b = NULL;
    if (!(g_rh_flags & (hand < 0 ? RH_HAND_EVENT : RH_SPECIFIC_HAND_EVENT))) return 0;
    if (!(env = fj_get_env()) || !g_rh_cls) return 0;
    if (stack && !stack_empty(stack)) {
        Nbt *c = stack_to_nbt(stack, "");
        size_t len = 0;
        uint8_t *data = nbt_serialize(c, &len);
        nbt_free(c);
        b = (*env)->NewByteArray(env, (jsize)len);
        if (b && data) (*env)->SetByteArrayRegion(env, b, 0, (jsize)len, (const jbyte *)data);
        free(data);
    }
    mods_draw_session_open();
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_rh_cls, m_rh_hand, hand, partial, pitch, swing, equip, b);
    mods_unlock();
    if (b) (*env)->DeleteLocalRef(env, b);
    if (fj_check(env, "RenderHooks.hand")) res = NULL;
    return rh_replay(env, res);
}

/* once a frame (mods_draw_frame): which events have handlers, which vanilla layers the player's renderers keep, which
 * kinds have a mod's layers */
static void rh_frame(void *ctx, int passes, float partial, int width, int height) {
    JNIEnv *env = fj_get_env();
    (void)ctx; (void)passes; (void)partial; (void)width; (void)height;
    if (!env || !g_rh_cls) return;
    mods_lock_forge();
    jintArray a = (jintArray)(*env)->CallStaticObjectMethod(env, g_rh_cls, m_rh_gate);
    mods_unlock();
    if (fj_check(env, "RenderHooks.gate") || !a) return;
    jsize n = (*env)->GetArrayLength(env, a);
    jint *v = (*env)->GetIntArrayElements(env, a, NULL);
    if (v && n >= 2) {
        g_rh_flags = v[0];
        g_rm_player_layers = (unsigned)v[1];
        memset(g_rh_kinds, 0, sizeof g_rh_kinds);
        for (jsize i = 2; i < n; i++) if (v[i] >= 0 && v[i] < 4096) g_rh_kinds[v[i] >> 3] |= (unsigned char)(1 << (v[i] & 7));
    }
    if (v) (*env)->ReleaseIntArrayElements(env, a, v, JNI_ABORT);
    (*env)->DeleteLocalRef(env, a);
}

static void install_render_hooks(JNIEnv *env) {
    jclass k = (*env)->FindClass(env, "slopcraft/forge/client/RenderHooks");
    if (!k) { (*env)->ExceptionClear(env); return; }
    g_rh_cls = (jclass)(*env)->NewGlobalRef(env, k);
    (*env)->DeleteLocalRef(env, k);
    m_rh_gate = (*env)->GetStaticMethodID(env, g_rh_cls, "gate", "()[I");
    m_rh_event = (*env)->GetStaticMethodID(env, g_rh_cls, "event", "(IZIDDDF)[Ljava/lang/Object;");
    m_rh_layers = (*env)->GetStaticMethodID(env, g_rh_cls, "layers", "(IFFFFFFF)[Ljava/lang/Object;");
    m_rh_hand = (*env)->GetStaticMethodID(env, g_rh_cls, "hand", "(IFFFF[B)[Ljava/lang/Object;");
    if (fj_check(env, "RenderHooks") || !m_rh_gate || !m_rh_event || !m_rh_layers || !m_rh_hand) { g_rh_cls = NULL; return; }
    ModDrawHooks h;
    memset(&h, 0, sizeof h);
    h.frame = rh_frame;
    mods_draw_hooks(&h);
    g_mods_draw_raw_hook = raw_hook;
    g_mods_forge_rm_render_event = rh_event;   /* [luaevents] mods.c owns the engine's pointer and calls this */
    g_rm_layers_hook = rh_layers;
    g_mods_forge_rm_hand = rh_hand;
    mods_install_event_hooks();
}

static void install_draw(JNIEnv *env) {
    ModDrawHooks h;
    if (!register_on(env, "slopcraft/forge/client/Draw", g_draw_natives, (int)(sizeof g_draw_natives / sizeof g_draw_natives[0]), &g_draw_cls)) return;
    m_draw_pass = (*env)->GetStaticMethodID(env, g_draw_cls, "pass", "(IFII)[Ljava/lang/Object;");
    if (!m_draw_pass) { fj_check(env, "Draw.pass"); g_draw_cls = NULL; return; }
    m_draw_hud_mask = (*env)->GetStaticMethodID(env, g_draw_cls, "hudCancelledMask", "()I");
    if (!m_draw_hud_mask) fj_check(env, "Draw.hudCancelledMask");
    m_draw_boss_answers = (*env)->GetStaticMethodID(env, g_draw_cls, "bossAnswers", "()[I");
    if (!m_draw_boss_answers) fj_check(env, "Draw.bossAnswers");
    memset(&h, 0, sizeof h);
    h.pass = draw_pass;
    mods_draw_hooks(&h);
    m_draw_item = (*env)->GetStaticMethodID(env, g_draw_cls, "itemStack", "([BI)[Ljava/lang/Object;");
    if (m_draw_item) {
        extern int (*g_mods_item_builtin_hook)(const ItemStack *st, int transform_slot);
        g_mods_item_builtin_hook = item_builtin;
    } else fj_check(env, "Draw.itemStack");
}

/* ------------------------------------------------------------------ slopcraft.forge.client.Sky: a dimension's sky
 * The Forge layer is the ModSkyHooks front end (mods_draw.c): the client world's WorldProvider asked each frame for
 * a Forge dimension, its IRenderHandlers recorded in place of the engine's sky, weather and clouds, and Forge's fog
 * events in every dimension. */

static jclass g_sky_cls;
static jmethodID m_sky_frame, m_sky_render, m_sky_fog_colors, m_sky_fog_density, m_sky_fog_render;

/* a recording ({int[] ops, float[] f, String[] strings, ...}) copied into a draw list */
static void recording_to_list(JNIEnv *env, jobjectArray res, ModDrawList *out) {
    jintArray ja = (jintArray)(*env)->GetObjectArrayElement(env, res, 0);
    jfloatArray jf = (jfloatArray)(*env)->GetObjectArrayElement(env, res, 1);
    jobjectArray js = (jobjectArray)(*env)->GetObjectArrayElement(env, res, 2);
    jsize n = ja ? (*env)->GetArrayLength(env, ja) : 0, nf = jf ? (*env)->GetArrayLength(env, jf) : 0;
    jsize ns = js ? (*env)->GetArrayLength(env, js) : 0;
    if (n) (*env)->GetIntArrayRegion(env, ja, 0, n, (jint *)mods_draw_ops_append(out, n));
    if (nf) (*env)->GetFloatArrayRegion(env, jf, 0, nf, (jfloat *)mods_draw_floats_append(out, nf));
    for (jsize i = 0; i < ns; i++) {
        char buf[512];
        jstring s = (jstring)(*env)->GetObjectArrayElement(env, js, i);
        fj_cstr(env, s, buf, sizeof buf);
        mods_draw_string(out, buf);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    if (ja) (*env)->DeleteLocalRef(env, ja);
    if (jf) (*env)->DeleteLocalRef(env, jf);
    if (js) (*env)->DeleteLocalRef(env, js);
}

static int sky_frame(void *ctx, int dim, float partial, ModSkyFrame *out) {
    JNIEnv *env = fj_get_env();
    jfloat v[18];
    (void)ctx;
    if (!env || !g_sky_cls) return 0;
    /* [luaevents] only a Forge WorldProvider's dimension: mods_draw.c asks every front end, and a Lua mod's is the Lua
     * API's to answer */
    const ModDimensionDef *d = mods_dimension_by_id(dim);
    if (!d || d->java <= 0) return 0;
    mods_lock_forge();
    jfloatArray a = (jfloatArray)(*env)->CallStaticObjectMethod(env, g_sky_cls, m_sky_frame, dim, partial);
    mods_unlock();
    if (fj_check(env, "Sky.frame") || !a) return 0;
    if ((*env)->GetArrayLength(env, a) < 18) { (*env)->DeleteLocalRef(env, a); return 0; }
    (*env)->GetFloatArrayRegion(env, a, 0, 18, v);
    (*env)->DeleteLocalRef(env, a);
    for (int i = 0; i < 3; i++) { out->sky[i] = v[i]; out->fog[i] = v[3 + i]; }
    out->star_brightness = v[6];
    out->cloud_height = v[7];
    out->flags = (int)v[8];
    for (int i = 0; i < 4; i++) out->sunrise[i] = v[9 + i];
    out->celestial = v[13];
    out->horizon = v[14];
    out->void_fog_factor = v[15];
    out->sun_brightness = v[16];
    return 1;
}

/* the renderer draws where the engine's sky would be: its recording replayed in a session its own GL calls may
 * split (a sky drawn from a vertex buffer of its own: Ice and Fire's), left empty for mods_sky_render */
static int sky_render(void *ctx, int what, float partial, ModDrawList *out) {
    JNIEnv *env = fj_get_env();
    ModDrawList l;
    (void)ctx; (void)out;
    if (!env || !g_sky_cls) return 0;
    mods_draw_session_open();
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_sky_cls, m_sky_render, what, partial);
    mods_unlock();
    if (fj_check(env, "Sky.render") || !res) {
        mods_draw_session_close(NULL);
        forge_gl_settle();
        return 0;
    }
    mods_draw_init(&l);
    recording_to_list(env, res, &l);
    (*env)->DeleteLocalRef(env, res);
    mods_draw_session_close(&l);
    mods_draw_free(&l);
    forge_gl_settle();
    return 1;
}

static int sky_fog_colors(void *ctx, float partial, float rgb[3]) {
    JNIEnv *env = fj_get_env();
    jfloat v[3];
    (void)ctx;
    if (!env || !g_sky_cls) return 0;
    mods_lock_forge();
    jfloatArray a = (jfloatArray)(*env)->CallStaticObjectMethod(env, g_sky_cls, m_sky_fog_colors, partial, rgb[0], rgb[1], rgb[2]);
    mods_unlock();
    if (fj_check(env, "Sky.fogColors") || !a) return 0;
    (*env)->GetFloatArrayRegion(env, a, 0, 3, v);
    (*env)->DeleteLocalRef(env, a);
    rgb[0] = v[0]; rgb[1] = v[1]; rgb[2] = v[2];
    return 1;
}

/* [luagui] EntityViewRenderEvent.CameraSetup and FOVModifier for the Forge mods (EntityRenderer.orientCamera /
 * getFOVModifier post them; render_world.c asks through mods.c's hooks) */
static jmethodID m_sky_camera, m_sky_fov;
static void sky_camera(float partial, float *yaw, float *pitch, float *roll) {
    JNIEnv *env = fj_get_env();
    jfloat v[3];
    if (!env || !g_sky_cls || !m_sky_camera) return;
    mods_lock_forge();
    jfloatArray a = (jfloatArray)(*env)->CallStaticObjectMethod(env, g_sky_cls, m_sky_camera, partial, *yaw, *pitch, *roll);
    mods_unlock();
    if (fj_check(env, "Sky.cameraSetup") || !a) return;
    (*env)->GetFloatArrayRegion(env, a, 0, 3, v);
    (*env)->DeleteLocalRef(env, a);
    *yaw = v[0]; *pitch = v[1]; *roll = v[2];
}
static float sky_fov(float partial, float fov) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_sky_cls || !m_sky_fov) return fov;
    mods_lock_forge();
    jfloat f = (*env)->CallStaticFloatMethod(env, g_sky_cls, m_sky_fov, partial, fov);
    mods_unlock();
    return fj_check(env, "Sky.fovModifier") ? fov : f;
}

static float sky_fog_density(void *ctx, float partial) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !g_sky_cls) return -1.0f;
    mods_lock_forge();
    jfloat d = (*env)->CallStaticFloatMethod(env, g_sky_cls, m_sky_fog_density, partial);
    mods_unlock();
    return fj_check(env, "Sky.fogDensity") ? -1.0f : d;
}

static int sky_fog_render(void *ctx, int mode, float far_dist, float partial, float out[5]) {
    JNIEnv *env = fj_get_env();
    jfloat v[5] = {0, -1, -1, -1, 0};
    (void)ctx;
    if (!env || !g_sky_cls) return 0;
    mods_lock_forge();
    jfloatArray a = (jfloatArray)(*env)->CallStaticObjectMethod(env, g_sky_cls, m_sky_fog_render, mode, far_dist, partial);
    mods_unlock();
    if (fj_check(env, "Sky.fogRender") || !a) return 0;
    jsize len = (*env)->GetArrayLength(env, a);
    (*env)->GetFloatArrayRegion(env, a, 0, len < 5 ? len : 5, v);
    (*env)->DeleteLocalRef(env, a);
    for (int i = 0; i < 5; i++) out[i] = v[i];
    return 1;
}

static jdoubleArray vec3_array(JNIEnv *env, Vec3d c) {
    double v[3] = {c.x, c.y, c.z};
    jdoubleArray a = (*env)->NewDoubleArray(env, 3);
    if (a) (*env)->SetDoubleArrayRegion(env, a, 0, 3, v);
    return a;
}

/* World.getSkyColorBody and getCloudColorBody of the client's world, at the view entity */
static jdoubleArray JNICALL n_sky_color_body(JNIEnv *env, jclass c, jfloat partial) {
    (void)c;
    if (!g_game.world || !g_game.player) return NULL;
    return vec3_array(env, rw_sky_color_body(g_game.world, rw_view_entity(g_game.player), partial));
}

static jdoubleArray JNICALL n_cloud_color_body(JNIEnv *env, jclass c, jfloat partial) {
    (void)c;
    if (!g_game.world) return NULL;
    return vec3_array(env, rw_cloud_color_body(g_game.world, partial));
}

/* WorldProvider.calculateCelestialAngle that does not move with the time (Registrar.pushDimension) */
static void JNICALL n_dim_celestial(JNIEnv *env, jclass c, jint dim, jfloat angle) {
    (void)env; (void)c;
    mods_dimension_set_celestial(dim, angle);
}

/* sound.c g_sound_mod_music_hook: WorldProvider.getMusicType of the client's world (Sky.music) */
static jmethodID m_sky_music;

static int sky_music(int dim, char *event, int event_size, int *min_delay, int *max_delay) {
    JNIEnv *env = fj_get_env();
    char buf[256];
    if (!env || !g_sky_cls || !m_sky_music) return 0;
    mods_lock_forge();
    jstring r = (jstring)(*env)->CallStaticObjectMethod(env, g_sky_cls, m_sky_music, dim);
    mods_unlock();
    if (fj_check(env, "Sky.music")) return 0;
    if (!r) return -1;
    fj_cstr(env, r, buf, sizeof buf);
    (*env)->DeleteLocalRef(env, r);
    char *a = strchr(buf, '|'), *b = a ? strchr(a + 1, '|') : NULL;
    if (!a || !b) return 0;
    *a = 0; *b = 0;
    snprintf(event, (size_t)event_size, "%s", buf);
    *min_delay = atoi(a + 1);
    *max_delay = atoi(b + 1);
    return 1;
}

static const JNINativeMethod g_sky_natives[] = {
    NM("nSkyColorBody", "(F)[D", n_sky_color_body),
    NM("nCloudColorBody", "(F)[D", n_cloud_color_body),
    NM("nDimCelestial", "(IF)V", n_dim_celestial),
};

static void install_sky(JNIEnv *env) {
    ModSkyHooks h;
    if (!register_on(env, "slopcraft/forge/client/Sky", g_sky_natives, (int)(sizeof g_sky_natives / sizeof g_sky_natives[0]), &g_sky_cls)) return;
    m_sky_frame = (*env)->GetStaticMethodID(env, g_sky_cls, "frame", "(IF)[F");
    m_sky_render = (*env)->GetStaticMethodID(env, g_sky_cls, "render", "(IF)[Ljava/lang/Object;");
    m_sky_fog_colors = (*env)->GetStaticMethodID(env, g_sky_cls, "fogColors", "(FFFF)[F");
    m_sky_fog_density = (*env)->GetStaticMethodID(env, g_sky_cls, "fogDensity", "(F)F");
    m_sky_fog_render = (*env)->GetStaticMethodID(env, g_sky_cls, "fogRender", "(IFF)[F");
    if (!m_sky_frame || !m_sky_render || !m_sky_fog_colors || !m_sky_fog_density || !m_sky_fog_render) {
        fj_check(env, "Sky");
        g_sky_cls = NULL;
        return;
    }
    memset(&h, 0, sizeof h);
    h.frame = sky_frame;
    h.render = sky_render;
    h.fog_colors = sky_fog_colors;
    h.fog_density = sky_fog_density;
    h.fog_render = sky_fog_render;
    mods_sky_hooks(&h);
    m_sky_camera = (*env)->GetStaticMethodID(env, g_sky_cls, "cameraSetup", "(FFFF)[F");   /* [luagui] */
    if (m_sky_camera) g_mods_forge_camera = sky_camera;
    else fj_check(env, "Sky.cameraSetup");
    m_sky_fov = (*env)->GetStaticMethodID(env, g_sky_cls, "fovModifier", "(FF)F");
    if (m_sky_fov) g_mods_forge_fov = sky_fov;
    else fj_check(env, "Sky.fovModifier");
    m_sky_music = (*env)->GetStaticMethodID(env, g_sky_cls, "music", "(I)Ljava/lang/String;");
    if (m_sky_music) g_sound_mod_music_hook = sky_music;
    else fj_check(env, "Sky.music");
}

/* ------------------------------------------------------------------ slopcraft.forge.client.Maps: a mod's maps
 * render_map.c's g_maps_mod_is_map_hook / g_maps_mod_data_hook: a Forge item that is an ItemMap (Twilight Forest's
 * magic and maze maps) is drawn as a filled map, from the item's own client MapData (Maps.data). Each stack's map is
 * kept here as an engine MapData, asked again at most every 50 ms; its colours are copied when their hash changes,
 * and the decorations that draw themselves draw when the map does, after the rest (MapData.mod_draw: r4, recorded and
 * replayed there and then, so their own GL calls happen in the map's drawing - Maps.decorations). */

static jclass g_maps_cls;
static jmethodID m_maps_is, m_maps_data, m_maps_decorations;
static signed char g_map_item_kind[4096];   /* 0 not asked, 1 a map, 2 not */

typedef struct ModMap {
    int item, damage;
    MapData d;
    int hash;
    double asked;
    int have;
    int own;                 /* r4: how many of its decorations draw themselves */
} ModMap;
enum { MOD_MAP_MAX = 256 };
static ModMap *g_mod_maps;   /* never moved once made: a MapData's texture and index point into it */
static int g_mod_map_count;

static int map_is(int item_id) {
    JNIEnv *env;
    if (item_id <= 0 || item_id >= 4096) return 0;
    if (g_map_item_kind[item_id]) return g_map_item_kind[item_id] == 1;
    const Item *it = item_by_id(item_id);
    if (!it || it->mod_handle <= 0 || !(env = fj_get_env()) || !g_maps_cls) { g_map_item_kind[item_id] = 2; return 0; }
    mods_lock_forge();
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_maps_cls, m_maps_is, item_id);
    mods_unlock();
    if (fj_check(env, "Maps.isMap")) r = JNI_FALSE;
    g_map_item_kind[item_id] = r ? 1 : 2;
    return r != 0;
}

static void mod_map_draw(const MapData *d, int in_frame) {
    JNIEnv *env = fj_get_env();
    if (d->mod_index < 0 || d->mod_index >= g_mod_map_count || !env || !m_maps_decorations) return;
    const ModMap *m = &g_mod_maps[d->mod_index];
    if (m->own <= 0) return;
    const Item *it = item_by_id(m->item);
    if (!it || it->mod_handle <= 0) return;
    ModDrawList l;
    mods_draw_session_open();
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_maps_cls, m_maps_decorations, (jint)m->item,
                                                                    (jint)m->damage, in_frame ? JNI_TRUE : JNI_FALSE);
    mods_unlock();
    mods_draw_init(&l);
    if (!fj_check(env, "Maps.decorations") && res) {
        list_from_java(env, res, &l);
        (*env)->DeleteLocalRef(env, res);
    }
    mods_draw_session_close(&l);
    mods_draw_free(&l);
    forge_gl_settle();
}

static MapData *mod_map_data(World *w, const ItemStack *st) {
    JNIEnv *env = fj_get_env();
    ModMap *m = NULL;
    (void)w;
    if (!env || !g_maps_cls || !map_is(st->id)) return NULL;
    for (int i = 0; i < g_mod_map_count; i++)
        if (g_mod_maps[i].item == st->id && g_mod_maps[i].damage == st->damage) { m = &g_mod_maps[i]; break; }
    if (!m) {
        if (!g_mod_maps) g_mod_maps = xcalloc(MOD_MAP_MAX, sizeof *g_mod_maps);
        if (g_mod_map_count >= MOD_MAP_MAX) return NULL;
        m = &g_mod_maps[g_mod_map_count];
        memset(m, 0, sizeof *m);
        m->item = st->id;
        m->damage = st->damage;
        m->hash = 0x7fffffff;
        m->asked = -1.0;
        m->d.id = st->damage;
        m->d.mod_draw = mod_map_draw;
        m->d.mod_index = g_mod_map_count++;
    }
    double now = plat_time();
    if (m->asked >= 0.0 && now - m->asked < 0.05) return m->have ? &m->d : NULL;
    m->asked = now;
    Nbt *c = stack_to_nbt(st, "");
    size_t len = 0;
    uint8_t *data = nbt_serialize(c, &len);
    nbt_free(c);
    jbyteArray b = (*env)->NewByteArray(env, (jsize)len);
    if (b && data) (*env)->SetByteArrayRegion(env, b, 0, (jsize)len, (const jbyte *)data);
    free(data);
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_maps_cls, m_maps_data, b, m->hash);
    mods_unlock();
    if (b) (*env)->DeleteLocalRef(env, b);
    if (fj_check(env, "Maps.data") || !res) { m->have = 0; return NULL; }
    jbyteArray colors = (jbyteArray)(*env)->GetObjectArrayElement(env, res, 0);
    if (colors) {
        if ((*env)->GetArrayLength(env, colors) >= 16384) {
            (*env)->GetByteArrayRegion(env, colors, 0, 16384, (jbyte *)m->d.colors);
            m->d.version++;
        }
        (*env)->DeleteLocalRef(env, colors);
    }
    jobject hash = (*env)->GetObjectArrayElement(env, res, 1);
    if (hash) {
        jclass ic = (*env)->FindClass(env, "java/lang/Integer");
        jmethodID iv = ic ? (*env)->GetMethodID(env, ic, "intValue", "()I") : NULL;
        if (iv) m->hash = (*env)->CallIntMethod(env, hash, iv);
        if (ic) (*env)->DeleteLocalRef(env, ic);
        (*env)->DeleteLocalRef(env, hash);
    }
    jintArray decos = (jintArray)(*env)->GetObjectArrayElement(env, res, 2);
    m->d.deco_count = 0;
    if (decos) {
        jsize n = (*env)->GetArrayLength(env, decos) / 5;
        jint *v = (*env)->GetIntArrayElements(env, decos, NULL);
        if (n > m->d.deco_cap) {
            m->d.deco_cap = n;
            m->d.decorations = xrealloc(m->d.decorations, sizeof(MapDecoration) * (size_t)n);
        }
        for (jsize i = 0; i < n; i++) {
            MapDecoration *md = &m->d.decorations[m->d.deco_count++];
            memset(md, 0, sizeof *md);
            md->type = v[i * 5];
            md->x = (signed char)v[i * 5 + 1];
            md->y = (signed char)v[i * 5 + 2];
            md->rotation = (signed char)v[i * 5 + 3];
        }
        (*env)->ReleaseIntArrayElements(env, decos, v, JNI_ABORT);
        (*env)->DeleteLocalRef(env, decos);
    }
    m->own = 0;
    jobject own = (*env)->GetObjectArrayElement(env, res, 3);
    if (own) {
        jclass ic = (*env)->FindClass(env, "java/lang/Integer");
        jmethodID iv = ic ? (*env)->GetMethodID(env, ic, "intValue", "()I") : NULL;
        if (iv) m->own = (*env)->CallIntMethod(env, own, iv);
        if (ic) (*env)->DeleteLocalRef(env, ic);
        (*env)->DeleteLocalRef(env, own);
    }
    (*env)->DeleteLocalRef(env, res);
    m->have = 1;
    return &m->d;
}

static void install_maps(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/client/Maps");
    if (!c) { (*env)->ExceptionClear(env); log_warn("forge: slopcraft/forge/client/Maps is not in the shim; a mod's maps are not drawn"); return; }
    g_maps_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_maps_is = (*env)->GetStaticMethodID(env, g_maps_cls, "isMap", "(I)Z");
    m_maps_data = (*env)->GetStaticMethodID(env, g_maps_cls, "data", "([BI)[Ljava/lang/Object;");
    m_maps_decorations = (*env)->GetStaticMethodID(env, g_maps_cls, "decorations", "(IIZ)[Ljava/lang/Object;");
    if (!m_maps_is || !m_maps_data || !m_maps_decorations) { fj_check(env, "Maps"); g_maps_cls = NULL; return; }
    g_maps_mod_is_map_hook = map_is;
    g_maps_mod_data_hook = mod_map_data;
}

/* ------------------------------------------------------------------ slopcraft.forge.Worldgen: chunk generators */

static jclass g_gen_cls;
static jmethodID m_gen_generate, m_gen_populate;

static int wg_generate(void *ctx, const char *name, World *w, int cx, int cz, uint16_t *primer, uint8_t *biomes) {
    JNIEnv *env = fj_get_env();
    (void)ctx; (void)w;
    if (!env || !g_gen_cls) return 0;
    jstring jn = fj_str(env, name);
    int gen = mods_gen_begin();          /* mods.c, A MOD'S WORLDGEN, LET INTO */
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_gen_cls, m_gen_generate, jn, cx, cz);
    mods_gen_end(gen);
    (*env)->DeleteLocalRef(env, jn);
    if (fj_check(env, "Worldgen.generate") || !res) return 0;
    jcharArray jp = (jcharArray)(*env)->GetObjectArrayElement(env, res, 0);
    jbyteArray jb = (jbyteArray)(*env)->GetObjectArrayElement(env, res, 1);
    if (jp && (*env)->GetArrayLength(env, jp) >= 65536) (*env)->GetCharArrayRegion(env, jp, 0, 65536, (jchar *)primer);
    if (jb && (*env)->GetArrayLength(env, jb) >= 256) (*env)->GetByteArrayRegion(env, jb, 0, 256, (jbyte *)biomes);
    if (jp) (*env)->DeleteLocalRef(env, jp);
    if (jb) (*env)->DeleteLocalRef(env, jb);
    (*env)->DeleteLocalRef(env, res);
    return 1;
}

static void wg_populate(void *ctx, const char *name, World *w, int cx, int cz) {
    JNIEnv *env = fj_get_env();
    (void)ctx; (void)w;
    if (!env || !g_gen_cls) return;
    jstring jn = fj_str(env, name);
    int gen = mods_gen_begin();
    (*env)->CallStaticVoidMethod(env, g_gen_cls, m_gen_populate, jn, cx, cz);
    mods_gen_end(gen);
    (*env)->DeleteLocalRef(env, jn);
    fj_check(env, "Worldgen.populate");
}

/* GameRegistry.generateWorld: the mods' IWorldGenerators of weight lo .. hi, at the end of every chunk's populate
 * (mods.c runs them in ranges around the Lua mods' generators, the one list sorted by weight) */
static jmethodID m_gen_generators;

static void wg_generators(World *w, int cx, int cz, int lo, int hi) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_gen_cls || !m_gen_generators) return;
    mods_lock_forge();
    int gen = mods_gen_begin();
    (*env)->CallStaticVoidMethod(env, g_gen_cls, m_gen_generators, w->dimension, cx, cz, lo, hi);
    mods_gen_end(gen);
    fj_check(env, "Worldgen.generators");
    mods_unlock();
}

/* Natural spawning in a mod's world (mods.h g_mods_possible_creatures_hook): Worldgen.possibleCreatures ->
 * {String[] registry names, int[] weight, min, max, placement per entry, float[] {spawning chance}}, or null */
static jmethodID m_gen_creatures;

/* the registry names the lists name, kept for the run (a mod's list is a handful of names, asked again and again) */
static const char *spawn_name(const char *n) {
    static char **names;
    static int count, cap;
    for (int i = 0; i < count; i++) if (!strcmp(names[i], n)) return names[i];
    if (count == cap) { cap = cap ? cap * 2 : 64; names = xrealloc(names, sizeof *names * (size_t)cap); }
    names[count] = xstrdup(n);
    return names[count++];
}

/* [forgegui] spawner.c g_forge_potential_spawns_hook: ForgeEventFactory.getPotentialSpawns for the engine's own list
 * of a vanilla world (Worldgen.potentialSpawns): WorldEvent.PotentialSpawns on the Forge layer's bus, the entries as
 * its handlers left them - orig[i] the place an entry had in the list as it came, or (<= -2) the identity of an entry
 * a handler added, the same SpawnListEntry object the same number - or -1 when a handler cancelled it */
static jmethodID m_gen_potential;
static volatile int g_tev_potential_spawns;   /* bit 16 of TerrainEvents.mask: a handler of the event (tev_mask) */

static int wg_potential_spawns(World *w, int cat, int x, int y, int z, ModSpawnEntry *e, int *orig, int n, int max) {
    JNIEnv *env = fj_get_env();
    int out = n;
    if (!g_tev_potential_spawns || !env || !g_gen_cls || !m_gen_potential || !w || w->is_remote) return n;
    jclass sc = (*env)->FindClass(env, "java/lang/String");
    jobjectArray names = sc ? (*env)->NewObjectArray(env, n, sc, NULL) : NULL;
    jintArray data = (*env)->NewIntArray(env, n * 5);
    if (!names || !data) {   /* the references that were made go: this thread never returns to Java */
        (*env)->ExceptionClear(env);
        if (data) (*env)->DeleteLocalRef(env, data);
        if (names) (*env)->DeleteLocalRef(env, names);
        if (sc) (*env)->DeleteLocalRef(env, sc);
        return n;
    }
    for (int i = 0; i < n; i++) {
        jint d[5] = {e[i].weight, e[i].min, e[i].max, e[i].placement, orig[i]};
        jstring s = fj_str(env, e[i].name);
        (*env)->SetObjectArrayElement(env, names, i, s);
        if (s) (*env)->DeleteLocalRef(env, s);
        (*env)->SetIntArrayRegion(env, data, i * 5, 5, d);
    }
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_gen_cls, m_gen_potential, w->dimension, cat, x, y, z,
                                                                    names, data);
    if (!fj_check(env, "Worldgen.potentialSpawns") && res) {
        if ((*env)->GetArrayLength(env, res) < 2) out = -1;   /* cancelled */
        else {
            jobjectArray jn = (jobjectArray)(*env)->GetObjectArrayElement(env, res, 0);
            jintArray jd = (jintArray)(*env)->GetObjectArrayElement(env, res, 1);
            int count = jn ? (*env)->GetArrayLength(env, jn) : 0;
            if (jd && (*env)->GetArrayLength(env, jd) >= count * 5) {
                jint *d = (*env)->GetIntArrayElements(env, jd, NULL);
                out = 0;
                for (int i = 0; d && i < count && out < max; i++) {
                    jstring s = (jstring)(*env)->GetObjectArrayElement(env, jn, i);
                    char name[128] = "";
                    if (s) { fj_cstr(env, s, name, sizeof name); (*env)->DeleteLocalRef(env, s); }
                    if (!name[0]) continue;
                    e[out].name = spawn_name(name);
                    e[out].weight = d[i * 5]; e[out].min = d[i * 5 + 1]; e[out].max = d[i * 5 + 2];
                    e[out].placement = d[i * 5 + 3];
                    orig[out] = d[i * 5 + 4];
                    out++;
                }
                if (d) (*env)->ReleaseIntArrayElements(env, jd, d, JNI_ABORT);
            }
            if (jn) (*env)->DeleteLocalRef(env, jn);
            if (jd) (*env)->DeleteLocalRef(env, jd);
        }
        (*env)->DeleteLocalRef(env, res);
    }
    mods_unlock();
    (*env)->DeleteLocalRef(env, names);
    (*env)->DeleteLocalRef(env, data);
    (*env)->DeleteLocalRef(env, sc);
    return out;
}

/* [forgegui] mods.h g_forge_ticket_event_hook: a Lua mod's ticket's ForceChunkEvent / UnforceChunkEvent on the Forge
 * layer's bus (ChunkLoading.luaTicket: a Ticket of the Lua mod's id) */
static jclass g_chunkloading_cls;
static jmethodID m_lua_ticket;

static void lua_ticket_event(int force, int dim, int cx, int cz, const char *mod, int type) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_chunkloading_cls || !m_lua_ticket) return;
    jstring m = fj_str(env, mod ? mod : "");
    mods_lock_forge();
    (*env)->CallStaticVoidMethod(env, g_chunkloading_cls, m_lua_ticket, force ? JNI_TRUE : JNI_FALSE, dim, cx, cz, m, type);
    mods_unlock();
    fj_check(env, "ChunkLoading.luaTicket");
    if (m) (*env)->DeleteLocalRef(env, m);
}

static int wg_possible_creatures(World *w, int what, int cat, int x, int y, int z, ModSpawnEntry *out, int max, float *chance) {
    JNIEnv *env = fj_get_env();
    int n = -1;
    if (!env || !g_gen_cls || !m_gen_creatures || !w || w->is_remote) return -1;
    mods_lock_forge();
    jobjectArray res = (jobjectArray)(*env)->CallStaticObjectMethod(env, g_gen_cls, m_gen_creatures, w->dimension, what, cat, x, y, z);
    if (!fj_check(env, "Worldgen.possibleCreatures") && res) {
        jobjectArray jn = (jobjectArray)(*env)->GetObjectArrayElement(env, res, 0);
        jintArray jd = (jintArray)(*env)->GetObjectArrayElement(env, res, 1);
        jfloatArray jc = (jfloatArray)(*env)->GetObjectArrayElement(env, res, 2);
        int count = jn ? (*env)->GetArrayLength(env, jn) : 0;
        if (jd && (*env)->GetArrayLength(env, jd) >= count * 4) {
            jint *d = (*env)->GetIntArrayElements(env, jd, NULL);
            n = 0;
            for (int i = 0; d && i < count && n < max; i++) {
                jstring s = (jstring)(*env)->GetObjectArrayElement(env, jn, i);
                char name[128] = "";
                if (s) { fj_cstr(env, s, name, sizeof name); (*env)->DeleteLocalRef(env, s); }
                if (!name[0]) continue;
                out[n].name = spawn_name(name);
                out[n].weight = d[i * 4]; out[n].min = d[i * 4 + 1]; out[n].max = d[i * 4 + 2]; out[n].placement = d[i * 4 + 3];
                n++;
            }
            if (d) (*env)->ReleaseIntArrayElements(env, jd, d, JNI_ABORT);
        }
        if (jc && chance && (*env)->GetArrayLength(env, jc) >= 1) {
            jfloat f = 0.0f;
            (*env)->GetFloatArrayRegion(env, jc, 0, 1, &f);
            *chance = f;
        }
        if (jn) (*env)->DeleteLocalRef(env, jn);
        if (jd) (*env)->DeleteLocalRef(env, jd);
        if (jc) (*env)->DeleteLocalRef(env, jc);
        (*env)->DeleteLocalRef(env, res);
    }
    mods_unlock();
    return n;
}

/* ---- the engine's generator of a dimension, as the IChunkGenerator a mod is handed (slopcraft.forge.EngineGenerator) */

static World *gen_world(int dim) {
    World *w = sv_world(dim);
    return w && w->generator && ext_server_thread() ? w : NULL;
}

/* ChunkGenerator*.generateChunk: the chunk the engine would generate there, not put into the world ->
 * {char[65536] legacy ids in ChunkPrimer's order, byte[256] biomes} */
static jobjectArray JNICALL n_gen_engine_generate(JNIEnv *env, jclass c, jint dim, jint x, jint z) {
    World *w = gen_world(dim);
    (void)c;
    if (!w) return NULL;
    gen_warm_structures(w->generator, w, x, z);
    Chunk *ch = gen_generate_chunk(w->generator, w, x, z);
    if (!ch) return NULL;
    Primer *p = xcalloc(1, sizeof *p);
    for (int s = 0; s < CHUNK_SECTIONS; s++) {
        const ChunkSection *sec = ch->sections[s];
        if (!sec) continue;
        for (int i = 0; i < 4096; i++) {
            int id = 0, meta = block_state_to_legacy(sec->blocks[i], &id);
            if (!id) continue;
            int lx = i & 15, lz = (i >> 4) & 15, y = (s << 4) | (i >> 8);
            p->data[(lx << 12) | (lz << 8) | y] = (uint16_t)((id << 4) | (meta & 15));
        }
    }
    jcharArray jp = (*env)->NewCharArray(env, 65536);
    jbyteArray jb = (*env)->NewByteArray(env, 256);
    jclass oc = (*env)->FindClass(env, "java/lang/Object");
    jobjectArray res = jp && jb && oc ? (*env)->NewObjectArray(env, 2, oc, NULL) : NULL;
    if (res) {
        (*env)->SetCharArrayRegion(env, jp, 0, 65536, (const jchar *)p->data);
        (*env)->SetByteArrayRegion(env, jb, 0, 256, (const jbyte *)ch->biomes);
        (*env)->SetObjectArrayElement(env, res, 0, jp);
        (*env)->SetObjectArrayElement(env, res, 1, jb);
    }
    free(p);
    world_chunk_free(ch);
    return res;
}

/* 0 populate (ChunkGenerator*.populate), 1 generateStructures, 2 isInsideStructure, 3 isPositionInStructure,
 * 4 isSwampHut, 5 recreateStructures */
static jint JNICALL n_gen_engine_op(JNIEnv *env, jclass c, jint dim, jint op, jint x, jint y, jint z, jstring name) {
    World *w = gen_world(dim);
    char n[64] = "";
    (void)c;
    if (!w) return 0;
    if (name) fj_cstr(env, name, n, sizeof n);
    switch (op) {
    case 0: gen_populate_raw(w->generator, w, x, z); return 1;
    case 1: {
        Chunk *ch = world_get_chunk_if_loaded(w, x, z);
        return ch && gen_generate_structures_at(w->generator, w, ch) ? 1 : 0;
    }
    case 2: return structs_inside_structure(w->generator, w, n, x, y, z);
    case 3: return structs_position_in_structure(w->generator, w, n, x, y, z);
    case 4: return structs_is_swamp_hut(w->generator, w, x, y, z);
    case 5: gen_recreate_structures(w->generator, w, x, z); return 1;
    default: return 0;
    }
}

/* World.isChunkGeneratedAt (loaded, or in the region file), for a findUnexplored search */
static int gen_chunk_generated_at(World *w, int cx, int cz) {
    if (world_get_chunk_if_loaded(w, cx, cz)) return 1;
    if (!w->dir[0]) return 0;
    char rd[1100];
    if (w->dimension == 0) snprintf(rd, sizeof rd, "%s/region", w->dir);
    else snprintf(rd, sizeof rd, "%s/DIM%d/region", w->dir, w->dimension);
    Nbt *root = region_read_chunk(rd, cx, cz);
    if (!root) return 0;
    nbt_free(root);
    return 1;
}

static jintArray JNICALL n_gen_engine_nearest(JNIEnv *env, jclass c, jint dim, jstring name, jint x, jint y, jint z,
                                              jboolean unexplored) {
    World *w = gen_world(dim);
    char n[64];
    int ox, oz;
    (void)c; (void)y;
    if (!w || !name) return NULL;
    fj_cstr(env, name, n, sizeof n);
    if (structs_find_nearest_ex(w->generator, w, n, x, z, unexplored ? 1 : 0, gen_chunk_generated_at, NULL, &ox, &oz) <= 0)
        return NULL;
    jint v[3] = {ox, 64, oz};
    jintArray a = (*env)->NewIntArray(env, 3);
    if (a) (*env)->SetIntArrayRegion(env, a, 0, 3, v);
    return a;
}

/* ---- Forge's terrain events (gen_biome.h GEV_*), slopcraft.forge.TerrainEvents */
static jclass g_tev_cls;
static jmethodID m_tev_mask, m_tev_fire, m_tev_replace, m_tev_noise, m_tev_mapgens, m_tev_carve, m_tev_structure,
                 m_tev_color;
static jmethodID m_gen_cascade;

static unsigned tev_mask(void) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_tev_cls) return 0;
    jint m = (*env)->CallStaticIntMethod(env, g_tev_cls, m_tev_mask);
    if (fj_check(env, "TerrainEvents.mask")) return 0;
    g_tev_potential_spawns = ((unsigned)m >> 16) & 1u;
    m = (jint)((unsigned)m & ~(1u << 16));
    /* bit 31: forge.cfg fixVanillaCascading (the engine's generators move the features Forge moves) */
    if (((unsigned)m >> 31) != (unsigned)g_gen_fix_vanilla_cascading) {
        g_gen_fix_vanilla_cascading = (int)((unsigned)m >> 31);
        if (g_gen_fix_vanilla_cascading) log_info("forge: forge.cfg fixVanillaCascading is on: the engine's generators move the features Forge moves");
    }
    return (unsigned)m & 0x7FFFFFFFu;
}

static jlongArray tev_rand_in(JNIEnv *env, const JRandom *r) {
    jlong v[3] = {0, 0, 0};
    if (r) {
        union { double d; int64_t l; } u;
        u.d = r->next_gaussian;
        v[0] = (jlong)r->seed; v[1] = (jlong)u.l; v[2] = r->have_gaussian;
    }
    jlongArray a = (*env)->NewLongArray(env, 3);
    if (a) (*env)->SetLongArrayRegion(env, a, 0, 3, v);
    return a;
}

static void tev_rand_out(JNIEnv *env, jlongArray a, JRandom *r) {
    jlong v[3];
    if (!a || !r) return;
    (*env)->GetLongArrayRegion(env, a, 0, 3, v);
    union { double d; int64_t l; } u;
    u.l = (int64_t)v[1];
    r->seed = (int64_t)v[0];
    r->next_gaussian = u.d;
    r->have_gaussian = v[2] != 0;
}

static int tev_fire(int ev, int type, World *w, JRandom *r, int cx, int cz, int x, int y, int z, int flag, int a0, int a1) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_tev_cls || !m_tev_fire) return 1;
    mods_lock();
    jlongArray ra = tev_rand_in(env, r);
    jint res = (*env)->CallStaticIntMethod(env, g_tev_cls, m_tev_fire, ev, type, w->dimension, cx, cz, x, y, z, flag, ra, a0, a1);
    if (fj_check(env, "TerrainEvents.fire")) res = 1;
    else tev_rand_out(env, ra, r);
    if (ra) (*env)->DeleteLocalRef(env, ra);
    mods_unlock();
    return res;
}

static jcharArray tev_primer_in(JNIEnv *env, const Primer *p) {
    jcharArray a = (*env)->NewCharArray(env, 65536);
    if (a) (*env)->SetCharArrayRegion(env, a, 0, 65536, (const jchar *)p->data);
    return a;
}

static int tev_replace_biome_blocks(World *w, int cx, int cz, Primer *p) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_tev_cls || !m_tev_replace || !w) return 1;
    mods_lock();
    jcharArray a = tev_primer_in(env, p);
    jboolean ok = a ? (*env)->CallStaticBooleanMethod(env, g_tev_cls, m_tev_replace, w->dimension, cx, cz, a) : JNI_TRUE;
    if (fj_check(env, "TerrainEvents.replaceBiomeBlocks")) ok = JNI_TRUE;
    else if (a) (*env)->GetCharArrayRegion(env, a, 0, 65536, (jchar *)p->data);
    if (a) (*env)->DeleteLocalRef(env, a);
    mods_unlock();
    return ok ? 1 : 0;
}

static int tev_init_noise_field(World *w, double *field, int n, int x, int y, int z, int sx, int sy, int sz) {
    JNIEnv *env = fj_get_env();
    int denied = 0;
    if (!env || !g_tev_cls || !m_tev_noise || !w) return 0;
    mods_lock();
    jdoubleArray a = (*env)->NewDoubleArray(env, n);
    if (a) {
        (*env)->SetDoubleArrayRegion(env, a, 0, n, field);
        jdoubleArray r = (jdoubleArray)(*env)->CallStaticObjectMethod(env, g_tev_cls, m_tev_noise, w->dimension, a, x, y, z, sx, sy, sz);
        if (!fj_check(env, "TerrainEvents.initNoiseField") && r) {
            jsize len = (*env)->GetArrayLength(env, r);
            memset(field, 0, sizeof(double) * (size_t)n);
            (*env)->GetDoubleArrayRegion(env, r, 0, len < n ? len : n, field);
            denied = 1;
        }
        if (r) (*env)->DeleteLocalRef(env, r);
        (*env)->DeleteLocalRef(env, a);
    }
    mods_unlock();
    return denied;
}

static unsigned tev_map_gens(World *w, int kind) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_tev_cls || !m_tev_mapgens || !w) return 0;
    mods_lock();
    jint bits = (*env)->CallStaticIntMethod(env, g_tev_cls, m_tev_mapgens, w->dimension, kind);
    if (fj_check(env, "TerrainEvents.initMapGens")) bits = 0;
    mods_unlock();
    return (unsigned)bits;
}

static void tev_carve(World *w, int type, int cx, int cz, Primer *p) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_tev_cls || !m_tev_carve || !w) return;
    mods_lock();
    jcharArray a = tev_primer_in(env, p);
    if (a) {
        (*env)->CallStaticVoidMethod(env, g_tev_cls, m_tev_carve, w->dimension, type, cx, cz, a);
        if (!fj_check(env, "TerrainEvents.mapGenCarve")) (*env)->GetCharArrayRegion(env, a, 0, 65536, (jchar *)p->data);
        (*env)->DeleteLocalRef(env, a);
    }
    mods_unlock();
}

static int tev_structure(World *w, int type, int op, JRandom *r, int cx, int cz, int x, int y, int z, int flag,
                         int *ox, int *oy, int *oz) {
    JNIEnv *env = fj_get_env();
    int res = 0;
    if (!env || !g_tev_cls || !m_tev_structure || !w) return 0;
    mods_lock();
    jlongArray ra = r ? tev_rand_in(env, r) : NULL;
    jintArray a = (jintArray)(*env)->CallStaticObjectMethod(env, g_tev_cls, m_tev_structure, w->dimension, type, op, cx, cz,
                                                           x, y, z, flag, ra);
    if (!fj_check(env, "TerrainEvents.mapGenStructure") && a) {
        jint v[4];
        (*env)->GetIntArrayRegion(env, a, 0, 4, v);
        res = v[0];
        if (ox) *ox = v[1];
        if (oy) *oy = v[2];
        if (oz) *oz = v[3];
        if (ra) tev_rand_out(env, ra, r);
    }
    if (a) (*env)->DeleteLocalRef(env, a);
    if (ra) (*env)->DeleteLocalRef(env, ra);
    mods_unlock();
    return res;
}

/* BiomeEvent.GetGrassColor / GetFoliageColor / GetWaterColor. The chunk mesher asks for colours on its own threads,
 * as vanilla's render workers do (and so, under Forge, post these events there); the answers are kept for a few
 * seconds (TEV_COLOR_TICKS client ticks) so that a mesh build costs a handful of calls into Java, not one per block. */
#define TEV_COLOR_SLOTS 4096
#define TEV_COLOR_TICKS 200   /* tick events: two a tick, START and END */
static struct { uint32_t key_hi, key_lo; int32_t color; } g_tev_colors[TEV_COLOR_SLOTS];
static NetMutex *g_tev_color_lock;
static int g_tev_color_ticks;

static int tev_biome_color(int ev, int biome, int original) {
    uint32_t hi = ((uint32_t)ev << 16) | ((uint32_t)biome & 0xFFFF) | 0x80000000u, lo = (uint32_t)original;
    uint32_t h = (hi * 2654435761u) ^ (lo * 40503u);
    int slot = (int)(h % TEV_COLOR_SLOTS);
    if (!g_tev_color_lock) return original;
    net_mutex_lock(g_tev_color_lock);
    if (g_tev_colors[slot].key_hi == hi && g_tev_colors[slot].key_lo == lo) {
        int c = g_tev_colors[slot].color;
        net_mutex_unlock(g_tev_color_lock);
        return c;
    }
    net_mutex_unlock(g_tev_color_lock);
    JNIEnv *env = fj_get_env();
    if (!env || !g_tev_cls || !m_tev_color) return original;
    jint c = (*env)->CallStaticIntMethod(env, g_tev_cls, m_tev_color, ev, biome, original);
    if (fj_check(env, "TerrainEvents.biomeColor")) c = original;
    net_mutex_lock(g_tev_color_lock);
    g_tev_colors[slot].key_hi = hi;
    g_tev_colors[slot].key_lo = lo;
    g_tev_colors[slot].color = c;
    net_mutex_unlock(g_tev_color_lock);
    return c;
}

/* a client or server tick: which events have handlers now, and the colours' turn to be asked again */
static void tev_tick(World *w) {
    (void)w;
    gen_events_refresh();
    if (g_tev_color_lock && ++g_tev_color_ticks >= TEV_COLOR_TICKS) {
        g_tev_color_ticks = 0;
        net_mutex_lock(g_tev_color_lock);
        memset(g_tev_colors, 0, sizeof g_tev_colors);
        net_mutex_unlock(g_tev_color_lock);
    }
}

/* Forge's cascade log (gen.c g_gen_cascade_hook): Worldgen.cascade names the mod on the stack, as Forge does */
static void tev_cascade(World *w, int cx, int cz, int pcx, int pcz) {
    JNIEnv *env = fj_get_env();
    if (!env || !g_gen_cls || !m_gen_cascade || !w) return;
    mods_lock();
    (*env)->CallStaticVoidMethod(env, g_gen_cls, m_gen_cascade, w->dimension, cx, cz, pcx, pcz);
    fj_check(env, "Worldgen.cascade");
    mods_unlock();
}

static void install_terrain_events(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "slopcraft/forge/TerrainEvents");
    if (!c) { (*env)->ExceptionClear(env); log_warn("forge: slopcraft.forge.TerrainEvents is not in the shim; Forge's terrain events are not posted"); return; }
    g_tev_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
#define TEV(m, n, s) if (!((m) = (*env)->GetStaticMethodID(env, g_tev_cls, n, s))) { fj_check(env, "TerrainEvents." n); g_tev_cls = NULL; return; }
    TEV(m_tev_mask, "mask", "()I");
    TEV(m_tev_fire, "fire", "(IIIIIIIII[JII)I");
    TEV(m_tev_replace, "replaceBiomeBlocks", "(III[C)Z");
    TEV(m_tev_noise, "initNoiseField", "(I[DIIIIII)[D");
    TEV(m_tev_mapgens, "initMapGens", "(II)I");
    TEV(m_tev_carve, "mapGenCarve", "(IIII[C)V");
    TEV(m_tev_structure, "mapGenStructure", "(IIIIIIIII[J)[I");
    TEV(m_tev_color, "biomeColor", "(III)I");
#undef TEV
    g_tev_color_lock = net_mutex_new();
    /* [luaevents] the Forge halves of hooks mods.c owns (it posts the Lua mods' events after these) */
    g_mods_forge_gen_mask = tev_mask;
    g_mods_forge_gen_event = tev_fire;
    g_mods_forge_replace_biome_blocks = tev_replace_biome_blocks;
    g_mods_forge_init_noise_field = tev_init_noise_field;
    g_gen_map_gens_hook = tev_map_gens;
    g_gen_map_gen_carve_hook = tev_carve;
    g_gen_map_gen_structure_hook = tev_structure;
    g_mods_forge_biome_color = tev_biome_color;
    mods_install_event_hooks();
}

static jboolean JNICALL n_gen_register(JNIEnv *env, jclass c, jstring name) {
    char n[96];
    ModChunkGenHooks h;
    (void)c;
    fj_cstr(env, name, n, sizeof n);
    memset(&h, 0, sizeof h);
    h.generate = wg_generate;
    h.populate = wg_populate;
    return mods_chunk_generator(n, &h) ? JNI_TRUE : JNI_FALSE;
}

static const JNINativeMethod g_gen_natives[] = {
    NM("nRegister", "(Ljava/lang/String;)Z", n_gen_register),
    NM("nEngineGenerate", "(III)[Ljava/lang/Object;", n_gen_engine_generate),
    NM("nEngineOp", "(IIIIILjava/lang/String;)I", n_gen_engine_op),
    NM("nEngineNearest", "(ILjava/lang/String;IIIZ)[I", n_gen_engine_nearest),
};

static void install_worldgen(JNIEnv *env) {
    if (!register_on(env, "slopcraft/forge/Worldgen", g_gen_natives, (int)(sizeof g_gen_natives / sizeof g_gen_natives[0]), &g_gen_cls)) return;
    m_gen_generate = (*env)->GetStaticMethodID(env, g_gen_cls, "generate", "(Ljava/lang/String;II)[Ljava/lang/Object;");
    m_gen_populate = (*env)->GetStaticMethodID(env, g_gen_cls, "populate", "(Ljava/lang/String;II)V");
    if (!m_gen_generate || !m_gen_populate) { fj_check(env, "Worldgen"); g_gen_cls = NULL; return; }
    m_gen_generators = (*env)->GetStaticMethodID(env, g_gen_cls, "generators", "(IIIII)V");
    if (m_gen_generators) mods_populate_listener(wg_generators);
    else fj_check(env, "Worldgen.generators");
    m_gen_cascade = (*env)->GetStaticMethodID(env, g_gen_cls, "cascade", "(IIIII)V");
    if (m_gen_cascade) g_gen_cascade_hook = tev_cascade;
    else fj_check(env, "Worldgen.cascade");
    m_gen_creatures = (*env)->GetStaticMethodID(env, g_gen_cls, "possibleCreatures", "(IIIIII)[Ljava/lang/Object;");
    if (m_gen_creatures) g_mods_possible_creatures_hook = wg_possible_creatures;
    else fj_check(env, "Worldgen.possibleCreatures");
    jclass cl = (*env)->FindClass(env, "slopcraft/forge/ChunkLoading");
    m_lua_ticket = cl ? (*env)->GetStaticMethodID(env, cl, "luaTicket", "(ZIIILjava/lang/String;I)V") : NULL;
    if (m_lua_ticket) {
        g_chunkloading_cls = (jclass)(*env)->NewGlobalRef(env, cl);
        g_forge_ticket_event_hook = lua_ticket_event;
    } else fj_check(env, "ChunkLoading.luaTicket");
    if (cl) (*env)->DeleteLocalRef(env, cl);
    m_gen_potential = (*env)->GetStaticMethodID(env, g_gen_cls, "potentialSpawns", "(IIIII[Ljava/lang/String;[I)[Ljava/lang/Object;");
    if (m_gen_potential) g_forge_potential_spawns_hook = wg_potential_spawns;
    else fj_check(env, "Worldgen.potentialSpawns");
    install_terrain_events(env);
}

/* ------------------------------------------------------------------ slopcraft.forge.Blocks: a Forge block's behaviour */

static jclass g_blocks_cls;
static jmethodID m_blocks_call;
enum { BC_PLACEMENT, BC_PLACED_BY, BC_ACTIVATED, BC_CLICKED, BC_NEIGHBOR, BC_TICK, BC_RANDOM, BC_DISPLAY, BC_COLLIDE,
       BC_WALK, BC_ADDED, BC_BROKEN, BC_WEAK, BC_STRONG, BC_GROW };

/* Blocks.call(what, block, dim, remote, x, y, z, meta, a, b, c, d, hx, hy, hz): -1 when it could not be made */
static int block_call(int what, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, int a, int b, int c,
                      int dd, float hx, float hy, float hz) {
    JNIEnv *env = fj_get_env();
    int id = 0, meta, r;
    if (!env || !g_blocks_cls || !w) return -1;
    meta = block_state_to_legacy((BState)s, &id);
    r = (*env)->CallStaticIntMethod(env, g_blocks_cls, m_blocks_call, what, d->id, w->dimension, w->is_remote ? JNI_TRUE : JNI_FALSE,
                                    x, y, z, meta, a, b, c, dd, hx, hy, hz);
    if (fj_check(env, "Blocks.call")) return -1;
    return r;
}

static uint32_t bh_placement(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, int face, float hx,
                             float hy, float hz, int meta, Entity *placer) {
    int m;
    (void)ctx;
    m = block_call(BC_PLACEMENT, d, w, x, y, z, block_state_from_meta(d->id, meta), placer ? placer->id : -1, face, 0, 0, hx, hy, hz);
    return m < 0 ? 0 : block_state_from_meta(d->id, m);
}

static void bh_placed_by(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, Entity *placer,
                         const ItemStack *stack) {
    (void)ctx;
    block_call(BC_PLACED_BY, d, w, x, y, z, s, placer ? placer->id : -1, stack ? stack->id : 0, stack ? stack->count : 0,
               stack ? stack->damage : 0, 0, 0, 0);
}

static int bh_activated(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, Entity *player,
                        int hand, int face, float hx, float hy, float hz) {
    (void)ctx;
    return block_call(BC_ACTIVATED, d, w, x, y, z, s, player ? player->id : -1, hand, face, 0, hx, hy, hz) > 0;
}

static void bh_clicked(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, Entity *player) {
    (void)ctx;
    block_call(BC_CLICKED, d, w, x, y, z, world_get_state(w, x, y, z), player ? player->id : -1, 0, 0, 0, 0, 0, 0);
}

static void bh_neighbor(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, int from, int fx,
                        int fy, int fz) {
    (void)ctx;
    block_call(BC_NEIGHBOR, d, w, x, y, z, s, from, fx, fy, fz, 0, 0, 0);
}

static void bh_tick(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, int kind) {
    (void)ctx;
    block_call(kind == MOD_BCB_RANDOM ? BC_RANDOM : kind == MOD_BCB_DISPLAY ? BC_DISPLAY : BC_TICK, d, w, x, y, z, s,
               0, 0, 0, 0, 0, 0, 0);
}

static void bh_entity(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, Entity *e, int walk) {
    (void)ctx;
    if (e) block_call(walk ? BC_WALK : BC_COLLIDE, d, w, x, y, z, s, e->id, 0, 0, 0, 0, 0, 0);
}

static void bh_added(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s) {
    (void)ctx;
    block_call(BC_ADDED, d, w, x, y, z, s, 0, 0, 0, 0, 0, 0, 0);
}

static void bh_broken(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s) {
    (void)ctx;
    block_call(BC_BROKEN, d, w, x, y, z, s, 0, 0, 0, 0, 0, 0, 0);
}

static int bh_grow(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s) {
    (void)ctx;
    return block_call(BC_GROW, d, w, x, y, z, s, 0, 0, 0, 0, 0, 0, 0) > 0;
}

static int bh_power(void *ctx, const ModBlockDef *d, World *w, int x, int y, int z, uint32_t s, int side, int strong) {
    int r;
    (void)ctx;
    r = block_call(strong ? BC_STRONG : BC_WEAK, d, w, x, y, z, s, side, 0, 0, 0, 0, 0, 0);
    return r < 0 ? 0 : r;
}

/* a Forge fluid, as an entity asks of it (mods.h g_forge_fluid_hook): Blocks.fluid */
static jmethodID m_blocks_fluid;
static int bh_fluid(int op, const Block *b, World *w, int x, int y, int z, double *out) {
    JNIEnv *env = fj_get_env();
    int ok = 0;
    if (!env || !g_blocks_cls || !m_blocks_fluid || !w) return 0;
    mods_lock();
    jdoubleArray a = (jdoubleArray)(*env)->CallStaticObjectMethod(env, g_blocks_cls, m_blocks_fluid, op, b->id, w->dimension,
                                                                 w->is_remote ? JNI_TRUE : JNI_FALSE, x, y, z);
    if (!fj_check(env, "Blocks.fluid") && a) {
        jsize n = (*env)->GetArrayLength(env, a);
        jdouble v[3] = {0, 0, 0};
        (*env)->GetDoubleArrayRegion(env, a, 0, n < 3 ? n : 3, v);
        for (int i = 0; i < (op == 0 ? 1 : op == 2 ? 2 : 3); i++) out[i] = v[i];
        ok = 1;
    }
    if (a) (*env)->DeleteLocalRef(env, a);
    mods_unlock();
    return ok;
}

/* a Java mod's fluid block for the Lua API (mods.h g_forge_fluid_block_hook): Blocks.fluidBlock */
static jmethodID m_blocks_fluid_block, m_blocks_fluids;
static int bh_fluid_block(int op, const Block *b, World *w, int x, int y, int z, const char *fluid, int amount, const Nbt *tag,
                          int doit, char *out, int out_n) {
    JNIEnv *env = fj_get_env();
    int ok = 0;
    /* op 4 (a BlockFluidBase's own density and temperature) is the block's alone: no world asked */
    if (!env || !g_blocks_cls || !m_blocks_fluid_block || !b || (op != 4 && (!w || w->is_remote))) return 0;
    mods_lock();
    jstring jf = fluid ? fj_str(env, fluid) : NULL;
    jbyteArray jt = tag ? fj_nbt_to_java(env, tag) : NULL;
    jstring r = (jstring)(*env)->CallStaticObjectMethod(env, g_blocks_cls, m_blocks_fluid_block, op, b->id, w ? w->dimension : 0, x, y, z,
                                                       jf, amount, jt, doit ? JNI_TRUE : JNI_FALSE);
    if (!fj_check(env, "Blocks.fluidBlock") && r) ok = fj_cstr(env, r, out, (size_t)out_n) ? 1 : 0;
    if (r) (*env)->DeleteLocalRef(env, r);
    if (jf) (*env)->DeleteLocalRef(env, jf);
    if (jt) (*env)->DeleteLocalRef(env, jt);
    mods_unlock();
    return ok;
}

/* the layer's FluidRegistry (mods.h g_forge_fluids_hook): Blocks.fluids */
static char *bh_fluids(void) {
    JNIEnv *env = fj_get_env();
    char *t = NULL;
    if (!env || !g_blocks_cls || !m_blocks_fluids) return NULL;
    mods_lock();
    jstring r = (jstring)(*env)->CallStaticObjectMethod(env, g_blocks_cls, m_blocks_fluids);
    if (!fj_check(env, "Blocks.fluids") && r) t = fj_cstr_dup(env, r);
    if (r) (*env)->DeleteLocalRef(env, r);
    mods_unlock();
    return t;
}

static void install_blocks(JNIEnv *env) {
    ModBlockHooks h;
    jclass c = (*env)->FindClass(env, "slopcraft/forge/Blocks");
    if (!c) { (*env)->ExceptionClear(env); log_warn("forge: slopcraft/forge/Blocks is not in the shim; Forge blocks behave as plain blocks"); return; }
    g_blocks_cls = (jclass)(*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    m_blocks_call = (*env)->GetStaticMethodID(env, g_blocks_cls, "call", "(IIIZIIIIIIIIFFF)I");
    if (!m_blocks_call) { fj_check(env, "Blocks.call"); g_blocks_cls = NULL; return; }
    m_blocks_fluid = (*env)->GetStaticMethodID(env, g_blocks_cls, "fluid", "(IIIZIII)[D");
    if (m_blocks_fluid) g_forge_fluid_hook = bh_fluid;
    else fj_check(env, "Blocks.fluid");
    m_blocks_fluid_block = (*env)->GetStaticMethodID(env, g_blocks_cls, "fluidBlock",
                                                     "(IIIIIILjava/lang/String;I[BZ)Ljava/lang/String;");
    if (m_blocks_fluid_block) g_forge_fluid_block_hook = bh_fluid_block;
    else fj_check(env, "Blocks.fluidBlock");
    m_blocks_fluids = (*env)->GetStaticMethodID(env, g_blocks_cls, "fluids", "()Ljava/lang/String;");
    if (m_blocks_fluids) g_forge_fluids_hook = bh_fluids;
    else fj_check(env, "Blocks.fluids");
    memset(&h, 0, sizeof h);
    h.placement = bh_placement;
    h.placed_by = bh_placed_by;
    h.activated = bh_activated;
    h.clicked = bh_clicked;
    h.neighbor = bh_neighbor;
    h.tick = bh_tick;
    h.entity = bh_entity;
    h.added = bh_added;
    h.broken = bh_broken;
    h.power = bh_power;
    h.grow = bh_grow;
    mods_block_hooks(1, &h);
}

/* [fgmisc] FML's plumbing: ChunkDataEvent, missing mappings, the handshake, ... (fml_install) */
#include "forge_fml.inc"

/* ------------------------------------------------------------------ CompoundDataFixer (slopcraft.forge.DataFixers)
 * Forge's one data fixer: a mod's init(modid, version) gives it a data version in the engine's fixer too
 * (datafix_mod_init), which writes it into ForgeDataVersion and, loading data older than it, calls df_fix with the
 * compound of each type the data holds; DataFixers.fix runs the mod's ModFixs of the type newer than the data's
 * version, as CompoundDataFixer.process does. A mod's walker (registerWalker) is one engine walker per type
 * (datafix_mod_walker) that hands the compound to DataFixers.walk; a walker's IDataFixerData.process comes back here
 * (DataFixers.nNested) and carries the engine's fixer into the nested compound (datafix_process_nested). The compound
 * crosses as NBT and comes back into the same node (cd_take_children), so it stays the engine's caller's. */
static jclass g_df_cls;
static jmethodID m_df_wants, m_df_fix, m_df_walk;

/* a compound back from Java into node, in place; NULL (nothing changed, or the Java side failed) leaves it be */
static void df_take(JNIEnv *env, Nbt *node, jbyteArray r) {
    Nbt *back = r ? fj_nbt_from_java(env, r) : NULL;
    if (r) (*env)->DeleteLocalRef(env, r);
    if (back && back->type == TAG_COMPOUND) cd_take_children(node, back);
    else nbt_free(back);
}

/* datafix.h DfModFixFn: the mod's fixes of the type newer than ver; the compound only crosses when there is one */
static Nbt *df_fix(void *ctx, const char *mod, DfType type, Nbt *tag, int ver) {
    JNIEnv *env = fj_get_env();
    jbyteArray r = NULL;
    (void)ctx;
    if (!env || !g_df_cls || !tag || tag->type != TAG_COMPOUND) return tag;
    jstring m = fj_str(env, mod);
    mods_lock_forge();
    jboolean want = (*env)->CallStaticBooleanMethod(env, g_df_cls, m_df_wants, m, (jint)type, (jint)ver);
    if (fj_check(env, "DataFixers.wants")) want = JNI_FALSE;
    if (want) {
        jbyteArray a = fj_nbt_to_java(env, tag);
        r = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_df_cls, m_df_fix, m, (jint)type, (jint)ver, a);
        if (a) (*env)->DeleteLocalRef(env, a);
        if (fj_check(env, "DataFixers.fix")) r = NULL;
    }
    mods_unlock();
    if (m) (*env)->DeleteLocalRef(env, m);
    df_take(env, tag, r);
    return tag;
}

/* datafix.h DfModWalkFn: the mods' walkers of the type over the compound */
static void df_walk(void *ctx, DfType type, Nbt *tag) {
    JNIEnv *env = fj_get_env();
    (void)ctx;
    if (!env || !g_df_cls || !m_df_walk || !tag || tag->type != TAG_COMPOUND) return;
    jbyteArray a = fj_nbt_to_java(env, tag);
    mods_lock_forge();
    jbyteArray r = (jbyteArray)(*env)->CallStaticObjectMethod(env, g_df_cls, m_df_walk, (jint)type, a);
    if (fj_check(env, "DataFixers.walk")) r = NULL;
    mods_unlock();
    if (a) (*env)->DeleteLocalRef(env, a);
    df_take(env, tag, r);
}

/* DataFixers.nInit: CompoundDataFixer.init for the engine; null, or why it refused (a Lua mod has the id) */
static jstring JNICALL n_df_init(JNIEnv *env, jclass c, jstring mod, jint version) {
    char m[96];
    const char *err = NULL;
    (void)c;
    if (!fj_cstr(env, mod, m, sizeof m)) return fj_str(env, "no mod id");
    if (datafix_mod_init(m, version, df_fix, NULL, &err)) return NULL;
    return fj_str(env, err ? err : "refused");
}

/* DataFixers.nWalker: the first walker a mod registers for a type makes the engine call DataFixers.walk for it */
static void JNICALL n_df_walker(JNIEnv *env, jclass c, jint type) {
    static uint8_t on[DF_TYPE_COUNT];
    (void)env; (void)c;
    if (type < 0 || type >= DF_TYPE_COUNT || on[type]) return;
    on[type] = 1;
    datafix_mod_walker((DfType)type, df_walk, NULL);
}

/* DataFixers.nNested: IDataFixerData.process from a walker - the compound through the fixer at the data's versions */
static jbyteArray JNICALL n_df_nested(JNIEnv *env, jclass c, jint type, jbyteArray nbt) {
    (void)c;
    if (type < 0 || type >= DF_TYPE_COUNT) return NULL;
    Nbt *n = fj_nbt_from_java(env, nbt);
    jbyteArray r = n && n->type == TAG_COMPOUND && datafix_process_nested((DfType)type, n) ? fj_nbt_to_java(env, n) : NULL;
    nbt_free(n);
    return r;
}

/* DataFixers.nDataVersion: IDataFixerData.getVersion - the version the data being fixed gives the mod */
static jint JNICALL n_df_data_version(JNIEnv *env, jclass c, jstring mod) {
    char m[96];
    (void)c;
    return fj_cstr(env, mod, m, sizeof m) ? datafix_data_version(m) : -1;
}

/* DataFixers.nFail: a mod's fix or walker threw; the engine's load fails as for an exception of vanilla's fixes */
static void JNICALL n_df_fail(JNIEnv *env, jclass c) { (void)env; (void)c; datafix_fail(); }

static const JNINativeMethod g_df_natives[] = {
    NM("nDataVersion", "(Ljava/lang/String;)I", n_df_data_version),
    NM("nFail", "()V", n_df_fail),
    NM("nInit", "(Ljava/lang/String;I)Ljava/lang/String;", n_df_init),
    NM("nWalker", "(I)V", n_df_walker),
    NM("nNested", "(I[B)[B", n_df_nested),
};

static void install_datafixers(JNIEnv *env) {
    if (!register_on(env, "slopcraft/forge/DataFixers", g_df_natives, (int)(sizeof g_df_natives / sizeof g_df_natives[0]), &g_df_cls))
        return;
    m_df_wants = (*env)->GetStaticMethodID(env, g_df_cls, "wants", "(Ljava/lang/String;II)Z");
    m_df_fix = m_df_wants ? (*env)->GetStaticMethodID(env, g_df_cls, "fix", "(Ljava/lang/String;II[B)[B") : NULL;
    m_df_walk = m_df_fix ? (*env)->GetStaticMethodID(env, g_df_cls, "walk", "(I[B)[B") : NULL;
    if (!m_df_walk) { fj_check(env, "DataFixers"); g_df_cls = NULL; }
}

/* ------------------------------------------------------------------ slopcraft.forge.FluidEvents [luasys]
 * Forge's FluidEvent on the shared bus: GameEvents numbers the engine's MOD_EV_FLUID_* as below, and a Java mod's
 * FluidTank's event, which Forge's bus has posted already, reaches the Lua handlers through nFire. */
typedef char fluid_event_numbers[MOD_EV_FLUID_MOTION == 173 && MOD_EV_FLUID_SPILLED == 176 ? 1 : -1];   /* GameEvents.FLUID_* */

static void JNICALL n_fluid_fire(JNIEnv *env, jclass c, jint kind, jint dim, jboolean remote, jint x, jint y, jint z,
                                 jstring fluid, jint amount, jstring tag, jint ev_amount) {
    char name[128], snbt[8192];
    (void)c;
    if (kind < 0 || kind > 3 || !mods_listened(MOD_EV_FLUID_MOTION + kind)) return;
    ModEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = MOD_EV_FLUID_MOTION + kind;
    ev.w = ext_world_of(dim, remote);
    ev.x = x; ev.y = y; ev.z = z;
    ev.s0 = fluid && fj_cstr(env, fluid, name, sizeof name) ? name : NULL;
    ev.i0 = amount;
    ev.i1 = ev_amount;
    ev.i2 = -2;            /* LUA_NOREF: a Java tank */
    ev.f0 = 1.0f;          /* posted on Forge's bus already: GameEvents does not post it again */
    Nbt *t = tag && fj_cstr(env, tag, snbt, sizeof snbt) ? nbt_parse_snbt(snbt) : NULL;
    ev.data = t;
    mods_fire(&ev);
    nbt_free(t);
}

static const JNINativeMethod g_fluid_natives[] = {
    NM("nFire", "(IIZIIILjava/lang/String;ILjava/lang/String;I)V", n_fluid_fire),
};

/* ------------------------------------------------------------------ install */

void forge_ext_install(JNIEnv *env) {
    gl_strings_load();          /* the engine's context is current on this (the game's) thread now */
    if (g_vanilla_lang_count < 0) {
        int n = 0;
        vanilla_languages(&g_vanilla_langs, &n, &g_vanilla_lang_cap);
        if (n > 0) g_vanilla_lang_count = n;
    }
    register_on(env, "slopcraft/forge/Engine", g_engine_natives, (int)(sizeof g_engine_natives / sizeof g_engine_natives[0]), NULL);
    if (register_on(env, "slopcraft/forge/Net", g_net_natives, (int)(sizeof g_net_natives / sizeof g_net_natives[0]), &g_net_cls)) {
        m_net_receive = (*env)->GetStaticMethodID(env, g_net_cls, "receive", "(Ljava/lang/String;ZII[B)V");
        if (!m_net_receive) { fj_check(env, "Net.receive"); g_net_cls = NULL; }
    }
    install_tiles(env);
    install_events(env);
    install_packs(env);
    install_screens(env);
    world_add_mod_list_hook(forge_mod_list_nbt);
    install_models(env);
    install_draw(env);
    install_render_hooks(env);
    register_on(env, "slopcraft/forge/client/GLBridge", g_glb_natives, (int)(sizeof g_glb_natives / sizeof g_glb_natives[0]), NULL);
    install_sky(env);
    install_maps(env);
    install_worldgen(env);
    install_blocks(env);
    install_ores(env);
    {
        jclass v = (*env)->FindClass(env, "slopcraft/forge/Villagers");
        if (v) {
            g_villagers_cls = (jclass)(*env)->NewGlobalRef(env, v);
            (*env)->DeleteLocalRef(env, v);
            m_villager_trades = (*env)->GetStaticMethodID(env, g_villagers_cls, "trades", "(IIIIIJ)J");
        }
        fj_check(env, "Villagers.trades");
    }
    fml_install(env);   /* [fgmisc] */
    install_datafixers(env);
    register_on(env, "slopcraft/forge/FluidEvents", g_fluid_natives, (int)(sizeof g_fluid_natives / sizeof g_fluid_natives[0]), NULL);
}
