/* game.c - Minecraft.java: startup, runGameLoop/runTick, input dispatch, click handling, world session management,
 * and EntityRenderer.updateCameraAndRender / renderWorldPass orchestration. */
#include "game.h"
#include "mods.h"
#include "gui.h"
#include "gui_screens.h"   /* [gui] narrator / options save for dispatchKeypresses */
#include "render.h"
#include "render_world.h"
#include "textures.h"
#include "model.h"
#include "assets.h"
#include "events.h"
#include "sound.h"
#include "audio.h"   /* sound_play_ex / sound_stop for jukebox records */
#include "particles.h"
#include "blocks_internal.h"
#include "net.h"
#include "server.h"
#include "render_tile.h"
#include "maps.h"
#include "advancements.h"
#include "commands.h"
#include "scoreboard.h"
#include "anvil_convert.h"
#include "dragon_fight.h"
#include "profiler.h"   /* Minecraft.profiler: the Shift+F3 pie chart sections */
#include "sandbox.h"    /* OpenBSD unveil + pledge; a no-op everywhere else */
#include "forge.h"      /* the optional Forge compatibility layer; empty inline functions unless FORGE is defined */
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>     /* _chdir */
#else
#include <unistd.h>     /* chdir */
#endif

Game g_game;

static double g_prof_frame;      /* SC_PROFILE: wall time of render_frame + buffer swap, summed over 20 frames */
static double g_render_start;    /* plat_time() when render_frame began: the chunk upload budget counts from here */
static double g_prof_ticks;      /* SC_PROFILE: wall time spent in run_tick (world ticks, chunk loading, saving) */

void world_tick_entities(World *w);
void world_random_ticks(World *w, int pcx, int pcz, int radius);
void world_free_entities(World *w);
void player_wake_up(Player *p);
void render_entities(World *w, Player *p, float partial, const Frustum *f);
void render_world_entities(World *w, Player *viewer, float partial, const Frustum *f);
void render_hand(Game *g, float partial);
/* mods.h (mods_draw.c): the mods' drawing passes; NULL without the mod layer */
void (*g_mods_draw_pass_hook)(int pass, float partial, int width, int height);
int  rm_toggle_debug_bounding_box(void);   /* render_mobs.c: RenderManager.setDebugBoundingBox (F3+B) */
void render_block_damage(Game *g, float partial);
void render_weather(Game *g, float partial);
void render_world_border(Game *g, float partial);   /* render_entities.c: RenderGlobal.renderWorldBorder */
void biome_colors_init(void);
void item_models_init(void);
void tile_furnaces_tick(World *w);
void tile_entities_tick(World *w);
int  game_script_mouse(int *x, int *y);
static void run_command_as_operator(Game *g, const char *line);
int  item_use_action(const ItemStack *s);
int  player_is_hand_active(Player *p);
void player_stop_active_hand(Player *p);

/* ------------------------------------------------------------------ screens */
Screen *screen_new(const ScreenClass *cls, void *data) {
    Screen *s = xcalloc(1, sizeof *s);
    s->cls = cls;
    s->data = data;
    return s;
}

static void update_scaled(Game *g) {
    int scale = 1;
    int limit = g_options.gui_scale ? g_options.gui_scale : 1000;
    while (scale < limit && g->display_width / (scale + 1) >= 320 && g->display_height / (scale + 1) >= 240) scale++;
    if (gui_is_unicode() && scale % 2 != 0 && scale != 1) scale--;   /* ScaledResolution: Minecraft.isUnicode */
    g->scale_factor = scale;
    g->scaled_width = (g->display_width + scale - 1) / scale;
    g->scaled_height = (g->display_height + scale - 1) / scale;
}

static void set_ingame_focus(Game *g) {
    if (g->in_game_has_focus || !g->focused) return;
    g->in_game_has_focus = 1;
    plat_grab_mouse(1);
    int dx, dy;
    plat_mouse_delta(&dx, &dy);
    g->left_click_counter = 10000;
}

static void set_ingame_not_focus(Game *g) {
    if (!g->in_game_has_focus) return;
    keys_unpress_all(&g_options);
    g->in_game_has_focus = 0;
    plat_grab_mouse(0);
}

int (*g_forge_screen_open_hook)(Game *g, const char *vanilla_name);
int g_forge_screen_event_posted;
int (*g_forge_screen_event_hook)(Game *g, int what, int a, int b, int c, float partial);

static int screen_event(Game *g, int what, int a, int b, int c, float partial) {
    return g_forge_screen_event_hook && g->screen ? g_forge_screen_event_hook(g, what, a, b, c, partial) : 0;
}

void game_display_screen(Game *g, Screen *s) {
    thread_guard_client_only("game_display_screen");
    /* Minecraft.displayGuiScreen posts GuiOpenEvent first: a mod may put its own screen up in place of this one
     * (IndustrialCraft's sound options), ask for none, or cancel the change */
    if (g_forge_screen_open_hook && !g_forge_screen_event_posted && (s || g->screen)) {
        int r = g_forge_screen_open_hook(g, s ? s->cls->name : NULL);
        if (r) {
            if (s) { free(s->data); free(s); }
            if (r == 1) return;
            s = NULL;
        }
    }
    if (g->screen) {
        screen_event(g, GSE_CLOSE, 0, 0, 0, 0.0f);
        if (g->screen->cls->close) g->screen->cls->close(g->screen, g);
        free(g->screen);
        g->screen = NULL;
    }
    if (!s && !g->world) s = screen_main_menu();
    else if (!s && g->player && g->player->dead) s = screen_game_over();
    g->screen = s;
    if (s) {
        set_ingame_not_focus(g);
        keys_unpress_all(&g_options);
        s->width = g->scaled_width;
        s->height = g->scaled_height;
        if (s->cls->init) s->cls->init(s, g);
        if (g->screen == s) screen_event(g, GSE_OPEN, 0, 0, 0, 0.0f);
    } else {
        sound_resume_all();     /* Minecraft.displayGuiScreen(null): SoundHandler.resumeSounds */
        set_ingame_focus(g);
    }
}

/* Minecraft.displayInGameMenu (Esc or lost focus with no screen open): GuiIngameMenu, and in single player
 * SoundHandler.pauseSounds */
static void display_in_game_menu(Game *g) {
    if (g->screen) return;
    game_display_screen(g, screen_pause());
    if (!net_active()) sound_pause_all();
}

void game_chat(Game *g, const char *fmt, ...) {
    thread_guard_client_only("game_chat");
    va_list ap;
    va_start(ap, fmt);
    if (g->chat_count == 100) {
        memmove(g->chat, g->chat + 1, sizeof(ChatLine) * 99);
        g->chat_count--;
    }
    ChatLine *c = &g->chat[g->chat_count++];
    vsnprintf(c->text, sizeof c->text, fmt, ap);
    c->created_tick = (int)g->ticks;
    c->id = 0;
    va_end(ap);
    log_info("[CHAT] %s", c->text);
}

void game_chat_id(Game *g, int id, const char *text) {
    if (id != 0) {   /* GuiNewChat.deleteChatLine */
        int k = 0;
        for (int i = 0; i < g->chat_count; i++) if (g->chat[i].id != id) g->chat[k++] = g->chat[i];
        g->chat_count = k;
    }
    game_chat(g, "%s", text);
    g->chat[g->chat_count - 1].id = id;
}

/* ------------------------------------------------------------------ hooks from game logic */
static void hook_play_sound(void *ctx, struct World *w, struct Entity *except, double x, double y, double z, const char *sound, int category, float vol, float pitch) {
    Game *g = ctx;
    (void)except;
    /* World.playSound -> ServerWorldEventHandler.playSoundToAllNearExcept -> PlayerList.sendToAllNearExcept: only a
     * player in the same dimension closer than (volume > 1 ? 16 * volume : 16) to the sound gets SPacketSoundEffect.
     * Without this every far-off mob's ambient and step sounds took one of the 28 voices, and the round-robin voice
     * stealing cut long sounds short (item.totem.use after a fall). */
    if (g && g->player && category != SC_MASTER) {
        if (w && g->world && w != g->world) return;
        double d = vol > 1.0f ? 16.0 * (double)vol : 16.0;
        double dx = x - g->player->e.posX, dy = y - g->player->e.posY, dz = z - g->player->e.posZ;
        if (dx * dx + dy * dy + dz * dz >= d * d) return;
    }
    sound_play_at(sound, category, (float)x, (float)y, (float)z, vol, pitch);
}

void sound_play_ui(const char *name, float pitch) { sound_play_at(name, SC_MASTER, 0, 0, 0, 0.25f, pitch); }

void parrot_set_partying_near(World *w, int x, int y, int z, int partying);   /* mobs_passive2.c */

static void hook_play_event(void *ctx, struct World *w, struct Entity *except, int type, int x, int y, int z, int data) {
    (void)except;
    /* ServerWorldEventHandler.playEvent -> PlayerList.sendToAllNearExcept(.., 64, dimension, SPacketEffect): only a
     * player within 64 blocks in the same dimension sees the event (World.playBroadcastSound's 1023 / 1028 / 1038 go
     * to everyone). Far-off events (sheep eating grass, bats taking off) no longer take sound voices. */
    Game *g = ctx;
    if (g && g->player && type != 1023 && type != 1028 && type != 1038) {
        if (w && g->world && w != g->world) return;
        double dx = x - g->player->e.posX, dy = y - g->player->e.posY, dz = z - g->player->e.posZ;
        if (dx * dx + dy * dy + dz * dz >= 64.0 * 64.0) return;
    }
    /* RenderGlobal.playEvent (subset with sounds + particles) */
    const char *snd = NULL;
    float vol = 1.0f, pitch = 1.0f;
    int cat = SC_BLOCKS;
    JRandom *r = &w->rand;
    switch (type) {
    case 1000: snd = "block.dispenser.dispense"; break;
    case 1001: snd = "block.dispenser.fail"; pitch = 1.2f; break;
    case 1002: snd = "block.dispenser.launch"; pitch = 1.2f; break;
    case 1003: snd = "entity.endereye.launch"; cat = SC_NEUTRAL; pitch = 1.2f; break;
    case 1004: snd = "entity.firework.shoot"; cat = SC_NEUTRAL; pitch = 1.2f; break;
    case 1005: snd = "block.iron_door.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1006: snd = "block.wooden_door.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1007: snd = "block.wooden_trapdoor.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1008: snd = "block.fence_gate.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1009: snd = "block.fire.extinguish"; vol = 0.5f; pitch = 2.6f + (jr_next_float(r) - jr_next_float(r)) * 0.8f; break;
    case 1011: snd = "block.iron_door.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1012: snd = "block.wooden_door.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1013: snd = "block.wooden_trapdoor.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1014: snd = "block.fence_gate.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1010:                                  /* BlockJukebox: start or stop the record */
        sound_stop("", SC_RECORDS);
        {
            int playing = 0;
            if (data > 0) {
                const Item *rec = item_by_id(data);
                if (rec && rec->kind == ITEM_OTHER && rec->name && !strncmp(rec->name, "record_", 7)) {
                    char ev[64];
                    snprintf(ev, sizeof ev, "record.%s", rec->name + 7);
                    sound_play_ex(ev, SC_RECORDS, x + 0.5f, y + 0.5f, z + 0.5f, 4.0f, 1.0f, 1);
                    playing = 1;
                }
            }
            /* RenderGlobal.playRecord: nearby parrots start (or stop) dancing */
            parrot_set_partying_near(w, x, y, z, playing);
        }
        return;
    /* The mob-noise group of RenderGlobal.playEvent, all with pitch (nextFloat - nextFloat) * 0.2 + 1. Without
     * these the emitting code ran and the sound was silently dropped: a ghast charging and firing, an enderdragon
     * or wither shooting, a zombie breaking a door, a villager being infected or cured, a bat taking off. */
    case 1015: snd = "entity.ghast.warn"; cat = SC_HOSTILE; vol = 10.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1016: snd = "entity.ghast.shoot"; cat = SC_HOSTILE; vol = 10.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1017: snd = "entity.enderdragon.shoot"; cat = SC_HOSTILE; vol = 10.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1018: snd = "entity.blaze.shoot"; cat = SC_HOSTILE; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1019: snd = "entity.zombie.attack_door_wood"; cat = SC_HOSTILE; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1020: snd = "entity.zombie.attack_iron_door"; cat = SC_HOSTILE; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1021: snd = "entity.zombie.break_door_wood"; cat = SC_HOSTILE; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1022: snd = "entity.wither.break_block"; cat = SC_HOSTILE; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1024: snd = "entity.wither.shoot"; cat = SC_HOSTILE; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1025: snd = "entity.bat.takeoff"; cat = SC_NEUTRAL; vol = 0.05f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1026: snd = "entity.zombie.infect"; cat = SC_HOSTILE; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1027: snd = "entity.zombie_villager.converted"; cat = SC_NEUTRAL; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
    case 1033: snd = "block.chorus_flower.grow"; break;
    case 1034: snd = "block.chorus_flower.death"; break;
    case 1035: snd = "block.brewing_stand.brew"; break;
    case 3000:
        particles_spawn(w, PT_EXPLOSION_HUGE, x + 0.5, y + 0.5, z + 0.5, 0, 0, 0, 0);
        snd = "block.end_gateway.spawn";
        vol = 10.0f;
        pitch = (1.0f + (jr_next_float(r) - jr_next_float(r)) * 0.2f) * 0.7f;
        break;
    case 3001: snd = "entity.enderdragon.growl"; cat = SC_HOSTILE; vol = 64.0f; pitch = 0.8f + jr_next_float(r) * 0.3f; break;
    case 1029: snd = "block.anvil.destroy"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1030: snd = "block.anvil.use"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1031: snd = "block.anvil.land"; vol = 0.3f; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1036: snd = "block.iron_trapdoor.close"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 1037: snd = "block.iron_trapdoor.open"; pitch = jr_next_float(r) * 0.1f + 0.9f; break;
    case 2000: {   /* dispenser smoke */
        int dx = data % 3 - 1, dz = data / 3 % 3 - 1;
        double px = x + (double)dx * 0.6 + 0.5, py = y + 0.5, pz = z + (double)dz * 0.6 + 0.5;
        for (int i = 0; i < 10; i++) {
            double sp = jr_next_double(r) * 0.2 + 0.01;
            double px2 = px + (double)dx * 0.01 + (jr_next_double(r) - 0.5) * (double)dz * 0.5;
            double py2 = py + (jr_next_double(r) - 0.5) * 0.5;
            double pz2 = pz + (double)dz * 0.01 + (jr_next_double(r) - 0.5) * (double)dx * 0.5;
            particles_spawn(w, PT_SMOKE_NORMAL, px2, py2, pz2, (double)dx * sp + jr_next_gaussian(r) * 0.01,
                            -0.03 + jr_next_gaussian(r) * 0.01, (double)dz * sp + jr_next_gaussian(r) * 0.01, 0);
        }
        return;
    }
    case 2005: {   /* ItemDye.spawnBonemealParticles */
        int n = data == 0 ? 15 : data;
        BState gs = world_get_state(w, x, y, z);
        if (bs_block(gs)->material == &MAT_AIR) return;
        AABB bb = bs_block(gs)->cls->bounding_box(bs_block(gs), gs, w, x, y, z);
        for (int i = 0; i < n; i++) {
            double vx = jr_next_gaussian(r) * 0.02, vy = jr_next_gaussian(r) * 0.02, vz = jr_next_gaussian(r) * 0.02;
            particles_spawn(w, PT_VILLAGER_HAPPY, (double)x + jr_next_float(r), (double)y + (double)jr_next_float(r) * bb.maxY,
                            (double)z + jr_next_float(r), vx, vy, vz, 0);
        }
        return;
    }
    case 2001: {
        int id = data & 4095, meta = data >> 12 & 15;
        BState s = block_state_from_legacy(id, meta);
        const Block *b = bs_block(s);
        if (b->material != &MAT_AIR) {
            const char *sound_type_break(SoundTypeId t);
            float sound_type_volume(SoundTypeId t), sound_type_pitch(SoundTypeId t);
            sound_play_at(sound_type_break(b->sound), SC_BLOCKS, x + 0.5f, y + 0.5f, z + 0.5f,
                          (sound_type_volume(b->sound) + 1.0f) / 2.0f, sound_type_pitch(b->sound) * 0.8f);
            particles_add_block_destroy(w, x, y, z, s);
        }
        return;
    }
    default: break;
    }
    if (snd) sound_play_at(snd, cat, x + 0.5f, y + 0.5f, z + 0.5f, vol, pitch);
}

static void hook_particle(void *ctx, struct World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {
    Game *g = ctx;
    /* the same guard hook_play_sound and hook_play_event carry: a World the renderer is not showing (a split
     * single player's WorldServer) has no particles to draw, and the server sends them as SPacketParticles */
    if (g && g->world && w && w != g->world) return;
    particles_spawn(w, type, x, y, z, vx, vy, vz, param);
}

static void hook_open_container(void *ctx, Player *p, int x, int y, int z, int kind) {
    Game *g = ctx;
    if (p != g->player) return;
    /* in multiplayer the server decides which window opens (SPacketOpenWindow), so screen_container returns NULL */
    Screen *sc = screen_container(kind, x, y, z);
    if (sc) game_display_screen(g, sc);
}

static void hook_open_sign(void *ctx, Player *p, int x, int y, int z) {
    Game *g = ctx;
    if (p != g->player) return;
    game_display_screen(g, screen_sign_editor(x, y, z));
}

static void hook_status(void *ctx, Player *p, const StatusMessage *m, int action_bar) {
    Game *g = ctx;
    /* EntityPlayerMP.sendStatusMessage goes to that player's connection; only the local EntityPlayerSP's lands in
     * this chat. A player the integrated server serves has its own route (server_window.c's status hook, in
     * front of this one) - and once the server has a thread, this chat buffer is not the server's to write. */
    if (p && g->player && p != g->player) return;
    /* the same component the server would send, formatted as an SPacketChat's is (getFormattedText) */
    char *json = status_message_json(m);
    char *text = json ? net_text_format_json(json) : NULL;
    free(json);
    if (!text) return;
    if (action_bar) {
        snprintf(g->title_overlay, sizeof g->title_overlay, "%s", text);
        g->title_overlay_time = 60;
    } else {
        game_chat(g, "%s", text);
    }
    free(text);
}

void dimension_tick(Game *g);
void dimension_render_overlay(Game *g, float partial);

/* Entity.changeDimension on the client.  A WorldClient never changes dimension by itself: the integrated server
 * does it and says so with SPacketRespawn, and the client-side prediction that walks into an End portal's
 * collision box is dropped here.  glue.c reaches the server's own path (server_queue_dimension_change) first. */
static void hook_dimension(void *ctx, Entity *e, int dim) {
    (void)ctx; (void)e; (void)dim;
}

/* the renderer's block / light listeners live with the client's world, which net_client.c creates through
 * gui_multiplayer.c's hook_world_created - single player included, because its world is a WorldClient too. */

/* ------------------------------------------------------------------ world sessions */
static RenderSettings render_settings(void) {
    RenderSettings rs;
    rs.render_distance = g_options.render_distance;
    rs.smooth_lighting = g_options.ao;
    rs.fancy_graphics = g_options.fancy_graphics;
    rs.mipmap_levels = g_options.mipmap_levels;
    rs.biome_blend = 1;
    return rs;
}


/* MinecraftServer.convertMapIfNeeded (IntegratedServer.loadAllWorlds): the server's IProgressUpdate only logs
 * "Converting... N%" at most once a second; Minecraft.launchIntegratedServer meanwhile redraws its
 * LoadingScreenRenderer every 200 ms with "Loading world" and the server's user message menu.convertingLevel
 * ("Converting world"), without a progress bar. The conversion runs synchronously here, so its progress callback
 * presents those frames and drains the window's events (resize / close / focus are applied, input is dropped).
 * SC_CONVERT_SHOT=<file.png> (developer aid) saves the first converting frame. */
typedef struct { Game *g; double log_time, draw_time; int shot_done; } ConvertProgress;
static void handle_event(Game *g, const Event *ev);
static void take_screenshot_to(Game *g, const char *path);

static void convert_draw(ConvertProgress *cp) {
    gui_draw_loading_screen(cp->g, i18n("menu.loadingLevel"), i18n("menu.convertingLevel"), -1);
    const char *shot = getenv("SC_CONVERT_SHOT");
    if (shot && shot[0] && !cp->shot_done) { take_screenshot_to(cp->g, shot); cp->shot_done = 1; }
    plat_swap_buffers();
    cp->draw_time = plat_time();
}

static void convert_progress(void *ctx, int percent) {
    ConvertProgress *cp = ctx;
    double now = plat_time();
    if (now - cp->log_time >= 1.0) { cp->log_time = now; log_info("Converting... %d%%", percent); }
    Event ev;
    while (plat_poll_event(&ev))
        if (ev.type == EV_RESIZE || ev.type == EV_CLOSE || ev.type == EV_FOCUS) handle_event(cp->g, &ev);
    if (now - cp->draw_time >= 0.2) convert_draw(cp);
}

static void convert_map_if_needed(Game *g, const char *dir) {
    if (!anvil_is_old_map_format(dir)) return;
    log_info("Converting map!");
    ConvertProgress cp = {g, plat_time(), 0.0, 0};
    convert_draw(&cp);
    anvil_convert_map_format(dir, convert_progress, &cp);
}

/* ------------------------------------------------------------------ single player (server.h)
 * Minecraft.launchIntegratedServer as vanilla writes it, and the only shape there is: the integrated server opens
 * the world and owns it, the client is handed a WorldClient over a loopback connection, and the two share nothing
 * by reference.  g->world is always a WorldClient in single player, exactly as it is in multiplayer. */
static int g_server_thread = -1;

/* the server's tick loop on a thread of its own */
void game_set_server_thread(int on) { g_server_thread = on ? 1 : 0; }

/* On by default, as vanilla's is: MinecraftServer.run has a thread of its own and the frame loop waits for no
 * world tick.  --no-server-thread (SC_SERVER_THREAD=0) puts it back on the frame loop, which is what a debugger
 * or a deterministic replay wants. A world with Lua mods keeps the thread too (mods.h, THREADING). */
int game_server_thread_enabled(void) {
    if (g_server_thread < 0) {
        const char *e = getenv("SC_SERVER_THREAD");
        g_server_thread = e && e[0] ? (e[0] != '0') : 1;
    }
    return g_server_thread;
}

/* shared by game_load_world and game_create_world_with: start the server on `dir` (creating the world from `ws`
 * when there is nothing there yet) and log the client in over the pipe. 1 ok. */
static int start_split_session(Game *g, const char *folder, const char *dir, const char *name, const WorldSettings *ws) {
    if (g->world) {
        if (g->world->is_remote) net_disconnect(g, NULL);
        else game_leave_world(g);
    }
    if (server_is_running()) server_stop();
    char err[256] = "";
    if (server_start_split(g, dir, name, ws, err, sizeof err) != 0) {
        log_warn("split: could not start the integrated server: %s", err);
        return 0;
    }
    snprintf(g->world_folder, sizeof g->world_folder, "%s", folder);
    if (!net_connect_local(g)) {
        server_stop();
        return 0;
    }
    /* the host's connection is in the list, so from here on only the server thread touches it (server.h) */
    if (game_server_thread_enabled()) server_thread_start();
    /* Minecraft.launchIntegratedServer holds its loading screen until the client has joined, and every caller of
     * game_load_world expects a world to be there when it returns (--exec and --look run straight after it). The
     * join is one round trip over the pipe, so this is a handful of milliseconds. */
    for (int i = 0; i < 2000 && net_active(); i++) {
        if (!server_has_thread()) server_tick_pre(g);
        net_poll(g);
        if (g->world && g->player) return 1;
        plat_sleep_ms(5);
    }
    log_warn("split: the integrated server did not answer the login");
    if (net_active()) net_disconnect(g, NULL);
    server_stop();
    return 0;
}

int game_load_world(Game *g, const char *folder) {
    /* [gui] Minecraft.launchIntegratedServer: loadWorld(null) first (a world is still loaded behind the title screen
     * after a hardcore "Delete World"), which start_split_session does */
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
    convert_map_if_needed(g, dir);
    return start_split_session(g, folder, dir, NULL, NULL);
}

int game_create_world_with(Game *g, const char *folder, const char *name, const WorldSettings *ws) {
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves", g->game_dir);
    dir_create(dir);
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
    return start_split_session(g, folder, dir, name, ws);
}

int game_create_world(Game *g, const char *folder, const char *name, int64_t seed, int game_type, const char *generator) {
    WorldSettings ws = {seed, game_type, 0, game_type == 1, 1, 0, generator, ""};
    return game_create_world_with(g, folder, name, &ws);
}

void uuid_to_string(int64_t most, int64_t least, char *out);   /* entity.c: UUID.toString */

static void world_client_reset(void);

/* Minecraft.loadWorld(null): the world belongs to the integrated server (single player and multiplayer alike), so
 * leaving it is a disconnect followed by MinecraftServer.stopServer - which is what saves it
 * (server_stop -> sv_uninstall_world -> world_save_all). */
void game_leave_world(Game *g) {
    if (!g->world) return;
    if (net_active()) net_disconnect(g, NULL);
    if (server_is_running()) server_stop();
    sb_close();                 /* the client's scoreboard mirror */
    world_client_reset();
    game_display_screen(g, screen_main_menu());
}

/* ------------------------------------------------------------------ commands */
/* --script and --exec are developer tools: they run with operator permission even in a world without cheats */
static void run_command_as_operator(Game *g, const char *line) {
    if (!g->world) return;
    World *w = g->world;
    int saved = w->info.allow_commands;
    w->info.allow_commands = 1;
    game_run_command(g, line);
    /* the command may have changed dimension, which frees this world and puts another in g->world; restore the
     * flag only if the world we raised it on is still the one there, rather than writing into a different one */
    if (g->world == w) w->info.allow_commands = saved;
}

void game_run_command(Game *g, const char *line) {
    Player *p = g->player;
    if (!p) return;
    if (net_active()) {
        /* The server tells a command from a chat message by the leading '/', so it has to survive the trip. Callers
         * are allowed to leave it off (the --exec and script "cmd" documentation says so, and the chat screen
         * strips nothing), and once single player runs through the server every one of those became a chat message
         * saying "gamemode 3" instead of the command. */
        if (line[0] == '/') net_send_chat(line);
        else {
            char slashed[512];
            snprintf(slashed, sizeof slashed, "/%s", line);
            net_send_chat(slashed);
        }
        return;
    }
    /* CommandHandler.executeCommand with the vanilla permission rules (src/commands.c) */
    commands_execute(g, line[0] == '/' ? line + 1 : line);
}

/* ------------------------------------------------------------------ clicking (Minecraft.clickMouse etc.) */
static double reach(Player *p) { return p->is_creative ? 5.0 : 4.5; }

static void update_mouse_over(Game *g, float partial) {
    Player *p = g->player;
    Entity *view = rw_view_entity(p);   /* rendering (rnd): EntityRenderer.getMouseOver casts from the view entity */
    Vec3d eye = entity_eye_pos(view, partial);
    Vec3d look = entity_look(view, partial);
    Vec3d end = v3d_add(eye, v3d_scale(look, reach(p)));
    g->hit = world_ray_trace(g->world, eye, end, 0, 0, 1);
    if (g->hit.type == HIT_MISS) memset(&g->hit, 0, sizeof g->hit);
    /* EntityRenderer.getMouseOver: entities up to the block hit (survival entity reach is 3 blocks) */
    double block_dist = reach(p);
    if (g->hit.type == HIT_BLOCK) {
        double dx = g->hit.hit.x - eye.x, dy = g->hit.hit.y - eye.y, dz = g->hit.hit.z - eye.z;
        block_dist = sqrt(dx * dx + dy * dy + dz * dz);
    }
    Vec3d hit_pos;
    Entity *target = world_ray_trace_entities(g->world, view, eye, end, block_dist, &hit_pos);
    if (target) {
        double dx = hit_pos.x - eye.x, dy = hit_pos.y - eye.y, dz = hit_pos.z - eye.z;
        if (!p->is_creative && dx * dx + dy * dy + dz * dz > 9.0) {
            if (g->hit.type != HIT_BLOCK) memset(&g->hit, 0, sizeof g->hit);
        } else {
            memset(&g->hit, 0, sizeof g->hit);
            g->hit.type = HIT_ENTITY;
            g->hit.entity = target;
            g->hit.hit = hit_pos;
        }
    }
}

static void click_mouse(Game *g) {
    Player *p = g->player;
    if (g->left_click_counter > 0) return;
    if (g->hit.type == HIT_ENTITY && g->hit.entity) {
        /* PlayerControllerMP.attackEntity: CPacketUseEntity ATTACK, then the local attack */
        if (net_active()) net_send_use_entity(g->hit.entity->id, 1, 0, 0, 0, 0);
        if (p->game_type != 3) player_attack_entity(p, g->hit.entity);
        else rw_spectate_click(p, g->hit.entity);   /* rendering (rnd): EntityPlayerMP.setSpectatingEntity */
    } else if (g->hit.type == HIT_BLOCK) {
        if (blk_material(world_get_state(g->world, g->hit.x, g->hit.y, g->hit.z)) != &MAT_AIR) {
            player_click_block(p, g->hit.x, g->hit.y, g->hit.z, g->hit.face);
        }
    } else {
        if (!p->is_creative) g->left_click_counter = 10;
        player_reset_attack_cooldown(p);
    }
    player_swing_arm(p);
}

static void right_click_mouse(Game *g) {
    Player *p = g->player;
    if (p->is_hitting) return;
    g->right_click_delay_timer = 4;
    /* EntityPlayerSP.isRowingBoat: riding a boat with a movement key held (set by updateRidden) */
    if (p->e.riding && entity_is_type(p->e.riding, "boat") &&
        (p->input.left_down || p->input.right_down || p->input.forward_down || p->input.back_down))
        return;
    for (int hand = 0; hand < 2; hand++) {
        ItemStack *st = hand ? &p->offhand : player_held(p);
        if (g->hit.type == HIT_ENTITY && g->hit.entity) {
            Entity *t = g->hit.entity;
            /* PlayerControllerMP.interactWithEntity(player, entity, ray, hand): CPacketUseEntity INTERACT_AT with the
             * hit position relative to the entity, then Entity.applyPlayerInteraction; only EntityArmorStand
             * overrides it, and on the client it answers SUCCESS unless it is a marker or a name tag is held (the
             * swap itself is the server's, from the packet). A spectator gets PASS without asking the entity. */
            Vec3d rel = {g->hit.hit.x - t->posX, g->hit.hit.y - t->posY, g->hit.hit.z - t->posZ};
            if (net_active()) net_send_use_entity(t->id, 2, hand, (float)rel.x, (float)rel.y, (float)rel.z);
            if (p->game_type != 3 && player_apply_entity_interaction(p, t, rel, hand)) return;
            if (net_active()) net_send_use_entity(t->id, 0, hand, 0, 0, 0);   /* interactWithEntity(player, entity, hand) */
            if (player_interact_entity(p, t, hand)) return;   /* EntityPlayer.interactOn: no swing */
        }
        if (g->hit.type == HIT_BLOCK && blk_material(world_get_state(g->world, g->hit.x, g->hit.y, g->hit.z)) != &MAT_AIR) {
            int before = st->count;
            int r = player_use_item_on_block(p, g->hit.x, g->hit.y, g->hit.z, g->hit.face, g->hit.hit, hand);
            if (r) {
                player_swing_hand(p, hand);
                if (!stack_empty(st) && (st->count != before || p->is_creative)) p->equipped_progress = 0.0f;
                return;
            }
        }
        if (stack_empty(st)) continue;
        if (player_use_item(p, hand)) { p->equipped_progress = 0.0f; return; }
    }
}

static void middle_click_mouse(Game *g) {
    if (g->hit.type == HIT_BLOCK) player_pick_block(g->player, g->hit.x, g->hit.y, g->hit.z);
    else if (g->hit.type == HIT_ENTITY && g->hit.entity) player_pick_entity(g->player, g->hit.entity);
}

static void send_click_block(Game *g, int left) {
    Player *p = g->player;
    if (!left) g->left_click_counter = 0;
    if (g->left_click_counter > 0) return;
    if (left && g->hit.type == HIT_BLOCK) {
        int x = g->hit.x, y = g->hit.y, z = g->hit.z;
        if (blk_material(world_get_state(g->world, x, y, z)) != &MAT_AIR && player_damage_block(p, x, y, z, g->hit.face)) {
            particles_add_block_hit(g->world, x, y, z, g->hit.face);
            player_swing_arm(p);
        }
    } else {
        player_reset_digging(p);
    }
}

/* ------------------------------------------------------------------ input */
/* [gui] Minecraft.dispatchKeypresses (in game before the key is handled, in a GUI after GuiScreen.keyTyped; never for
 * repeats): the fullscreen and screenshot keys, and ctrl+B cycling the narrator */
static void dispatch_keypresses(Game *g, int key) {
    if (key == 0) return;
    if (key == g_options.keys[KB_FULLSCREEN].code) {
        g_options.fullscreen = !g_options.fullscreen;
        plat_set_fullscreen(g_options.fullscreen);
    } else if (key == g_options.keys[KB_SCREENSHOT].code) {
        game_screenshot(g);
    } else if (key == KEY_B && (plat_key_down(KEY_LCONTROL) || plat_key_down(KEY_RCONTROL))) {
        /* setOptionValue(NARRATOR, 1): without a text-to-speech engine the mode stays off and the toast says so */
        g_options.narrator = narrator_active() ? (g_options.narrator + 1) % 4 : 0;
        narrator_announce_mode(g_options.narrator);
        gui_save_options(g);
        if (g->screen && g->screen->cls->init && !strcmp(g->screen->cls->name, "ScreenChatOptions"))
            g->screen->cls->init(g->screen, g);   /* ScreenChatOptions.updateNarratorButton */
    }
}

static int script_f3_held;   /* rendering (rnd): the script op "f3 <key>" presses a key with F3 held */
static int action_key_f3;    /* Minecraft.actionKeyF3: F3 was used as a modifier, so its release must not toggle */

static unsigned char script_keys_held[256];   /* the script ops key / keyup, so modifier checks see them held */
static double debug_crash_key_press_time = -1.0;   /* Minecraft.debugCrashKeyPressTime (seconds, -1 = none) */

/* game.h: a key a --script "key" op holds (the container screens' shift-click reads it with the real keyboard) */
int game_script_key_held(int key) { return key > 0 && key < 256 && script_keys_held[key]; }
static unsigned char script_buttons_held[8];   /* the script ops down / up, so a drag across slots sees the button held */
int game_script_button_held(int button) { return button >= 0 && button < 8 && script_buttons_held[button]; }

static int key_held(int key) {
    return plat_key_down(key) || (key > 0 && key < 256 && script_keys_held[key]) || (key == KEY_F3 && script_f3_held);
}
static int shift_key_down(void) { return key_held(KEY_LSHIFT) || key_held(KEY_RSHIFT); }   /* GuiScreen.isShiftKeyDown */
static int alt_key_down(void) { return key_held(KEY_LMENU) || key_held(KEY_RMENU); }       /* GuiScreen.isAltKeyDown */

/* Minecraft.debugFeedbackTranslated: bold yellow "[Debug]: " then the message */
static void debug_feedback_text(Game *g, const char *text) {
    game_chat(g, "\xc2\xa7" "e\xc2\xa7" "l%s\xc2\xa7" "r %s", i18n("debug.prefix"), text);
}
static void debug_feedback(Game *g, const char *key) { debug_feedback_text(g, i18n(key)); }

/* runTickKeyboard, at the top of every keyboard event: F3+C held for six seconds throws "Manually triggered debug
 * crash". The crash report goes where Minecraft.displayCrashReport writes it, then the game exits with -1. */
static void debug_crash_key_check(Game *g) {
    if (debug_crash_key_press_time > 0.0) {
        if (plat_time() - debug_crash_key_press_time >= 6.0) {
            char dir[1200], path[1300], stamp[32];
            time_t t = time(NULL);
            strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", localtime(&t));
            snprintf(dir, sizeof dir, "%s/crash-reports", g->game_dir);
            dir_create_all(dir);
            snprintf(path, sizeof path, "%s/crash-%s-client.txt", dir, stamp);
            char report[512];
            strftime(stamp, sizeof stamp, "%d/%m/%y %H:%M", localtime(&t));
            int n = snprintf(report, sizeof report,
                             "---- Minecraft Crash Report ----\n// Don't be sad, have a hug! <3\n\nTime: %s\n"
                             "Description: Manually triggered debug crash\n\njava.lang.Throwable\n", stamp);
            file_write(path, (const uint8_t *)report, (size_t)n);
            log_warn("#@!@# Game crashed! Crash report saved to: #@!@# %s", path);
            exit(-1);
        }
        if (!key_held(KEY_C) || !key_held(KEY_F3)) debug_crash_key_press_time = -1.0;
    } else if (key_held(KEY_C) && key_held(KEY_F3)) {
        action_key_f3 = 1;
        debug_crash_key_press_time = plat_time();
    }
}

/* Returns Minecraft.runTickKeyboard's bl2 (processKeyF3): the key was swallowed as an F3 combination, so its key
 * binding must NOT fire. Without that, F3+A also strafes left, F3+F swaps hands, F3+T opens chat, and so on.
 * 1.12.2 has A B D F G H N P Q T here; C is the crash key above, and there is no F3+I or F3+C copy yet. */
static int handle_key_in_game(Game *g, int key) {
    Player *p = g->player;
    if (key == KEY_ESCAPE) { display_in_game_menu(g); return 0; }
    if (key_held(KEY_F3)) {
        switch (key) {
        case KEY_D:   /* GuiNewChat.clearChatMessages(false): the lines only, the sent history stays */
            gui_chat_clear(g, 0);
            action_key_f3 = 1; return 1;
        case KEY_F: {   /* setOptionValue(RENDER_DISTANCE, shift ? -1 : 1), which also saves the options */
            int old = g_options.render_distance, rd = old + (shift_key_down() ? -1 : 1);
            g_options.render_distance = rd < 2 ? 2 : rd > 32 ? 32 : rd;   /* valueMax is 32 on a 64-bit JVM */
            if (g->world && g_options.render_distance != old) { RenderSettings rs = render_settings(); chunks_settings_changed(&rs); }
            gui_save_options(g);
            char num[16];
            snprintf(num, sizeof num, "%d", g_options.render_distance);
            debug_feedback_text(g, i18n_fmt("debug.cycle_renderdistance.message", num));
            action_key_f3 = 1; return 1;
        }
        case KEY_Q: {   /* the help list: the message through debugFeedbackTranslated, the lines as plain chat */
            static const char *const help[] = {
                "debug.reload_chunks.help", "debug.show_hitboxes.help", "debug.clear_chat.help",
                "debug.cycle_renderdistance.help", "debug.chunk_boundaries.help", "debug.advanced_tooltips.help",
                "debug.creative_spectator.help", "debug.pause_focus.help", "debug.help.help",
                "debug.reload_resourcepacks.help"};
            debug_feedback(g, "debug.help.message");
            for (size_t i = 0; i < sizeof help / sizeof *help; i++) game_chat(g, "%s", i18n(help[i]));
            action_key_f3 = 1; return 1;
        }
        case KEY_A:
            chunks_settings_changed(&(RenderSettings){g_options.render_distance, g_options.ao, g_options.fancy_graphics, g_options.mipmap_levels, 1});
            debug_feedback(g, "debug.reload_chunks.message");
            action_key_f3 = 1; return 1;
        case KEY_H:
            g_options.advanced_tooltips = !g_options.advanced_tooltips;
            debug_feedback(g, g_options.advanced_tooltips ? "debug.advanced_tooltips.on" : "debug.advanced_tooltips.off");
            gui_save_options(g);                     /* Minecraft.processKeyF3 H saves the options */
            action_key_f3 = 1; return 1;
        case KEY_N:
            /* processKeyF3 N: canUseCommand(2) or the error; then creative <-> spectator only, sent as the chat
             * command (so the server's permission rules and feedback apply), nothing in survival or adventure */
            if (!g->world || !g->world->info.allow_commands) debug_feedback(g, "debug.creative_spectator.error");
            else if (p->game_type == 1) game_run_command(g, "/gamemode spectator");
            else if (p->game_type == 3) game_run_command(g, "/gamemode creative");
            action_key_f3 = 1; return 1;
        /* rendering (rnd): Minecraft.processKeyF3 B (RenderManager.setDebugBoundingBox) and G (chunk borders) */
        case KEY_B:
            debug_feedback(g, rm_toggle_debug_bounding_box() ? "debug.show_hitboxes.on" : "debug.show_hitboxes.off");
            action_key_f3 = 1; return 1;
        case KEY_G:
            debug_feedback(g, rw_toggle_chunk_borders() ? "debug.chunk_boundaries.on" : "debug.chunk_boundaries.off");
            action_key_f3 = 1; return 1;
        case KEY_T:
            debug_feedback(g, "debug.reload_resourcepacks.message");
            game_refresh_resources(g);
            action_key_f3 = 1; return 1;
        case KEY_P:
            g_options.pause_on_lost_focus = !g_options.pause_on_lost_focus;
            debug_feedback(g, g_options.pause_on_lost_focus ? "debug.pause_focus.on" : "debug.pause_focus.off");
            gui_save_options(g);
            action_key_f3 = 1; return 1;
        default: break;
        }
    }
    if (key == KEY_F1) g_options.hide_gui = !g_options.hide_gui;
    if (key == g_options.keys[KB_TOGGLE_PERSPECTIVE].code) {
        g_options.third_person_view = (g_options.third_person_view + 1) % 3;
        /* rendering (rnd): processKeyBinds reloads the view entity's shader in first person, drops it in third */
        if (g_options.third_person_view == 0) post_load_entity_shader(rw_view_entity(p));
        else if (g_options.third_person_view == 1) post_load_entity_shader(NULL);
    }
    for (int i = 0; i < 9; i++) {
        if (key != g_options.keys[KB_HOTBAR_1 + i].code) continue;
        if (p->game_type == 3) gui_spectator_hotbar_selected(i);   /* GuiSpectator.onHotbarSelected */
        else p->current_item = i;
    }
    return 0;
}

static void process_key_binds(Game *g) {
    Player *p = g->player;
    while (key_is_pressed(&g_options, KB_TOGGLE_PERSPECTIVE)) {}
    while (key_is_pressed(&g_options, KB_INVENTORY)) {
        /* PlayerControllerMP.isRidingHorse: EntityPlayerSP.sendHorseInventory instead of GuiInventory */
        if (p->e.riding && horse_open_inventory(p->e.riding, &p->e)) continue;
        tutorial_open_inventory();   /* [gui] Tutorial.openInventory */
        game_display_screen(g, screen_inventory());
    }
    while (key_is_pressed(&g_options, KB_ADVANCEMENTS)) game_display_screen(g, screen_advancements());
    while (key_is_pressed(&g_options, KB_SWAP_HANDS)) {
        if (p->game_type != 3) {
            if (net_active()) net_send_dig(DIG_SWAP_HANDS, 0, 0, 0, 0);
            ItemStack t = p->offhand; p->offhand = *player_held(p); *player_held(p) = t;
        }
    }
    while (key_is_pressed(&g_options, KB_DROP)) {
        if (p->game_type == 3) continue;
        int all = plat_key_down(KEY_LCONTROL);
        if (net_active()) {
            ItemStack *held = player_held(p);
            net_send_dig(all ? DIG_DROP_ALL : DIG_DROP_ITEM, 0, 0, 0, 0);
            if (!stack_empty(held)) { held->count -= all ? held->count : 1; if (held->count <= 0) { stack_free(held); memset(held, 0, sizeof *held); } }
        } else {
            player_drop_item(p, all);
        }
    }
    if (g_options.chat_visibility != 2) {   /* [gui] Minecraft.processKeyBinds: not while the chat is Hidden */
        while (key_is_pressed(&g_options, KB_CHAT)) game_display_screen(g, screen_chat(""));
        if (!g->screen && key_is_pressed(&g_options, KB_COMMAND)) game_display_screen(g, screen_chat("/"));
    }
    if (g->screen) return;
    int using_item = player_is_hand_active(p);
    if (using_item) {
        if (!key_is_down(&g_options, KB_USE)) {
            if (net_active()) net_send_dig(DIG_RELEASE_USE_ITEM, 0, 0, 0, 0);
            player_stop_active_hand(p);
        }
        while (key_is_pressed(&g_options, KB_ATTACK)) {}
        while (key_is_pressed(&g_options, KB_USE)) {}
        while (key_is_pressed(&g_options, KB_PICK_ITEM)) {}
    } else {
        while (key_is_pressed(&g_options, KB_ATTACK)) click_mouse(g);
        while (key_is_pressed(&g_options, KB_USE)) right_click_mouse(g);
        while (key_is_pressed(&g_options, KB_PICK_ITEM)) middle_click_mouse(g);
    }
    if (key_is_down(&g_options, KB_USE) && g->right_click_delay_timer == 0 && !using_item) right_click_mouse(g);
    send_click_block(g, key_is_down(&g_options, KB_ATTACK) && g->in_game_has_focus);
}

static void handle_event(Game *g, const Event *ev) {
    switch (ev->type) {
    case EV_CLOSE: g->running = 0; break;
    case EV_RESIZE:
        g->display_width = ev->x > 0 ? ev->x : 1;
        g->display_height = ev->y > 0 ? ev->y : 1;
        update_scaled(g);
        if (g->screen) {
            g->screen->width = g->scaled_width;
            g->screen->height = g->scaled_height;
            if (g->screen->cls->init) g->screen->cls->init(g->screen, g);
            screen_event(g, GSE_OPEN, 0, 0, 0, 0.0f);
        }
        break;
    case EV_FOCUS:
        g->focused = ev->focused;
        if (!ev->focused && g->world && !g->screen && g_options.pause_on_lost_focus) display_in_game_menu(g);
        if (!ev->focused) set_ingame_not_focus(g);
        break;
    case EV_KEY_DOWN:
        if (!ev->repeat) debug_crash_key_check(g);   /* runTickKeyboard: first thing for every keyboard event */
        if (g->screen) {
            if (screen_event(g, GSE_KEY, ev->key, 0, 0, 0.0f)) break;
            if (g->screen->cls->key) g->screen->cls->key(g->screen, g, ev->key, 0);
            if (!ev->repeat) dispatch_keypresses(g, ev->key);   /* [gui] after GuiScreen.keyTyped */
            if (ev->key == KEY_F4 && !ev->repeat) post_switch_use_shader();   /* rendering (rnd): runTickKeyboard F4 */
        } else if (g->world) {
            if (ev->key == KEY_F4 && !ev->repeat) post_switch_use_shader();   /* rendering (rnd): switchUseShader */
            if (!ev->repeat) {
                dispatch_keypresses(g, ev->key);   /* [gui] runTickKeyboard: before the key is handled */
                /* runTickKeyboard: a key consumed as an F3 combination has its binding cleared instead of set */
                if (handle_key_in_game(g, ev->key)) {
                    keys_set_state(&g_options, ev->key, 0);
                } else {
                    keys_set_state(&g_options, ev->key, 1);
                    keys_on_press(&g_options, ev->key);
                    if (!g->screen) mods_event_key_input(ev->key, 1);   /* FMLCommonHandler.fireKeyInput */
                }
                /* runTickKeyboard: with the pie chart up, 0 goes back to the parent section and 1-9 open a child */
                if (g_options.show_debug_profiler_chart) {
                    if (ev->key == KEY_0) gui_debug_profiler_select(0);
                    else if (ev->key >= KEY_1 && ev->key <= KEY_9) gui_debug_profiler_select(ev->key - KEY_1 + 1);
                }
            }
        }
        break;
    case EV_KEY_UP:
        debug_crash_key_check(g);
        keys_set_state(&g_options, ev->key, 0);
        if (!g->screen && g->world) mods_event_key_input(ev->key, 0);
        /* runTickKeyboard: the debug overlay toggles when F3 is RELEASED, and not at all if F3 was used as a
         * modifier meanwhile. Outside the screen/world guard, as vanilla's release branch is. Shift / Alt held at
         * that moment open the profiler pie / the lagometer with it. */
        if (ev->key == KEY_F3) {
            if (action_key_f3) action_key_f3 = 0;
            else {
                g_options.show_debug_info = !g_options.show_debug_info;
                g_options.show_debug_profiler_chart = g_options.show_debug_info && shift_key_down();
                g_options.show_lagometer = g_options.show_debug_info && alt_key_down();
            }
        }
        break;
    case EV_CHAR:
        if (g->screen && !screen_event(g, GSE_KEY, 0, (int)ev->chr, 0, 0.0f) && g->screen && g->screen->cls->key)
            g->screen->cls->key(g->screen, g, 0, ev->chr);
        break;
    case EV_MOUSE_DOWN:
        if (g->screen) {
            int mx = ev->x / g->scale_factor, my = ev->y / g->scale_factor;
            if (screen_event(g, GSE_MOUSE, mx, my, ev->key, 0.0f)) break;
            if (g->screen->cls->mouse_down) g->screen->cls->mouse_down(g->screen, g, mx, my, ev->key);
        } else if (g->world) {
            if (!g->in_game_has_focus) { set_ingame_focus(g); break; }
            keys_set_state(&g_options, ev->key - 100, 1);
            /* Minecraft.runTickMouse: the middle button opens the spectator menu while spectating */
            if (g->player && g->player->game_type == 3 && ev->key == MOUSE_MIDDLE) gui_spectator_middle_click();
            else keys_on_press(&g_options, ev->key - 100);
            mods_event_key_input(ev->key - 100, 1);   /* FMLCommonHandler.fireMouseInput */
        }
        break;
    case EV_MOUSE_UP:
        keys_set_state(&g_options, ev->key - 100, 0);
        screen_event(g, GSE_RELEASE, ev->x / g->scale_factor, ev->y / g->scale_factor, ev->key, 0.0f);
        if (g->screen && g->screen->cls->mouse_up) g->screen->cls->mouse_up(g->screen, g, ev->x / g->scale_factor, ev->y / g->scale_factor, ev->key);
        break;
    case EV_MOUSE_WHEEL:
        if (g->screen) {
            if (screen_event(g, GSE_WHEEL, ev->wheel, 0, 0, 0.0f)) break;
            if (g->screen->cls->wheel) g->screen->cls->wheel(g->screen, g, ev->wheel);
        } else if (g->player && g->player->game_type == 3 && ev->wheel) {
            /* spectators scroll the menu, or change their flying speed (PlayerCapabilities.setFlySpeed) */
            int d = ev->wheel > 0 ? 1 : -1;
            if (gui_spectator_menu_active()) gui_spectator_scroll(-d);
            else g->player->fly_speed = clampf(g->player->fly_speed + (float)d * 0.005f, 0.0f, 0.2f);
        } else if (g->player && g->player->game_type != 3) {
            int d = ev->wheel > 0 ? -1 : ev->wheel < 0 ? 1 : 0;
            g->player->current_item = (g->player->current_item + d + 9) % 9;
        }
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ ticking */
static void update_movement_input(Game *g) {
    Player *p = g->player;
    MovementInput *mi = &p->input;
    int active = !g->screen || !g->screen->cls->pauses_game;
    int f = active && key_is_down(&g_options, KB_FORWARD), b = active && key_is_down(&g_options, KB_BACK);
    int l = active && key_is_down(&g_options, KB_LEFT), r = active && key_is_down(&g_options, KB_RIGHT);
    if (g->screen) f = b = l = r = 0;
    mi->move_forward = (float)(f - b);
    mi->move_strafe = (float)(l - r);
    mi->forward_down = f; mi->back_down = b; mi->left_down = l; mi->right_down = r;
    mi->jump = !g->screen && key_is_down(&g_options, KB_JUMP);
    /* rendering (rnd): EntityPlayerSP.isCurrentViewEntity - no walking or jumping while the camera is elsewhere */
    if (rw_view_entity(p) != &p->e) { mi->move_forward = mi->move_strafe = 0.0f; mi->jump = 0; }
    mi->sneak = !g->screen && key_is_down(&g_options, KB_SNEAK);
    if (mi->sneak) {
        mi->move_strafe = (float)((double)mi->move_strafe * 0.3);
        mi->move_forward = (float)((double)mi->move_forward * 0.3);
    }
    p->sprint_key_down = !g->screen && key_is_down(&g_options, KB_SPRINT);
    if (player_is_hand_active(p)) { mi->move_strafe *= 0.2f; mi->move_forward *= 0.2f; }
    tutorial_handle_movement(mi->forward_down, mi->back_down, mi->left_down, mi->right_down, mi->jump);   /* [gui] */
}

/* ------------------------------------------------------------------ WorldClient.updateBlocks: cave mood sounds
 * Every client tick the visible chunk square (render distance around the player's chunk) is walked in the iteration
 * order of its java.util.HashSet (bucket of ChunkPos.hashCode, then insertion order), skipping the chunks already
 * visited in this round (previousActiveChunkSet), at most 10 per tick. While ambienceTicks is 0 each visited chunk draws
 * a position from the updateLCG; dark air there (block light <= rand(8), no sky light) between 2 and 16 blocks from
 * the player plays ambient.cave and waits rand(12000) + 6000 ticks. */
#define MOOD_MAX_CHUNKS (65 * 65)
#define MOOD_SET 16384
typedef struct { int cx, cz; uint32_t bucket; int order; } MoodChunk;
static struct {
    World *world;              /* the WorldClient this state belongs to (a new one per world / dimension) */
    JRandom rand;              /* WorldClient's World.rand (new Random()) */
    int ambience_ticks;        /* ambienceTicks = rand.nextInt(12000) */
    int32_t update_lcg;        /* World.updateLCG = new Random().nextInt() */
    uint32_t cap;              /* the visibleChunks HashMap table size (clear() never shrinks it) */
    int64_t prev[MOOD_SET];    /* previousActiveChunkSet (open addressing, INT64_MIN = empty) */
    int prev_n;
    MoodChunk vis[MOOD_MAX_CHUNKS];
} g_mood;

static int64_t mood_key(int cx, int cz) { return ((int64_t)cx << 32) ^ (int64_t)(uint32_t)cz; }
static uint32_t mood_slot(int64_t k) { uint64_t h = (uint64_t)k * 0x9E3779B97F4A7C15ULL; return (uint32_t)(h >> 50) & (MOOD_SET - 1); }
static int mood_prev_has(int64_t k) {
    for (uint32_t i = mood_slot(k);; i = (i + 1) & (MOOD_SET - 1)) {
        if (g_mood.prev[i] == INT64_MIN) return 0;
        if (g_mood.prev[i] == k) return 1;
    }
}
static void mood_prev_clear(void) { for (int i = 0; i < MOOD_SET; i++) g_mood.prev[i] = INT64_MIN; g_mood.prev_n = 0; }
static void mood_prev_add(int64_t k) {
    uint32_t i = mood_slot(k);
    while (g_mood.prev[i] != INT64_MIN) { if (g_mood.prev[i] == k) return; i = (i + 1) & (MOOD_SET - 1); }
    g_mood.prev[i] = k;
    g_mood.prev_n++;
}

static int mood_cmp(const void *a, const void *b) {
    const MoodChunk *x = a, *y = b;
    if (x->bucket != y->bucket) return x->bucket < y->bucket ? -1 : 1;
    return x->order - y->order;
}

/* WorldClient.playMoodSoundAndCheckLight (the relight check part is done by the lighting code) */
static void mood_chunk(World *w, Player *p, int bx, int bz, Chunk *c) {
    /* World.playMoodSoundAndCheckLight (super call): chunk.enqueueRelightChecks() on the client's chunk */
    if (c) world_chunk_enqueue_relight_checks(w, c);
    if (g_mood.ambience_ticks != 0) return;
    g_mood.update_lcg = (int32_t)((uint32_t)g_mood.update_lcg * 3u + 1013904223u);
    int32_t n3 = g_mood.update_lcg >> 2;
    int x = (n3 & 15) + bx, z = (n3 >> 8 & 15) + bz, y = n3 >> 16 & 255;
    BState s = c ? world_get_state(w, x, y, z) : 0;   /* an unloaded (empty) chunk reads as air */
    if (blk_material(s) != &MAT_AIR) return;
    if (!(world_get_light(w, x, y, z, 0) <= jr_next_int_n(&g_mood.rand, 8))) return;
    if (world_get_light_for(w, LIGHT_SKY, x, y, z) > 0) return;
    double dx = p->e.posX - (x + 0.5), dy = p->e.posY - (y + 0.5), dz = p->e.posZ - (z + 0.5);
    double d = dx * dx + dy * dy + dz * dz;
    if (d > 4.0 && d < 256.0) {
        sound_play_at("ambient.cave", SC_AMBIENT, (float)(x + 0.5), (float)(y + 0.5), (float)(z + 0.5), 0.7f,
                      0.8f + jr_next_float(&g_mood.rand) * 0.2f);
        g_mood.ambience_ticks = jr_next_int_n(&g_mood.rand, 12000) + 6000;
    }
}

static void world_client_reset(void) { g_mood.world = NULL; }   /* the next world is a new WorldClient */

int world_client_ambience_ticks(int set) {
    if (set >= 0) g_mood.ambience_ticks = set;
    return g_mood.ambience_ticks;
}

void world_client_update_blocks(Game *g) {
    World *w = g->world;
    Player *p = g->player;
    if (g_mood.world != w) {   /* new WorldClient */
        g_mood.world = w;
        jr_seed(&g_mood.rand, (int64_t)(plat_time() * 1e9) ^ (int64_t)(intptr_t)w);
        g_mood.ambience_ticks = jr_next_int_n(&g_mood.rand, 12000);
        JRandom r;
        jr_seed(&r, (int64_t)(plat_time() * 1e6) * 6364136223846793005LL);
        g_mood.update_lcg = jr_next_int(&r);
        g_mood.cap = 16;
        mood_prev_clear();
    }
    /* refreshVisibleChunks */
    int n = g_options.render_distance;
    if (n > 32) n = 32;
    if (n < 0) n = 0;
    int pcx = floor_i(p->e.posX / 16.0), pcz = floor_i(p->e.posZ / 16.0);
    int count = 0;
    for (int i = -n; i <= n; i++)
        for (int j = -n; j <= n; j++) {
            MoodChunk *m = &g_mood.vis[count];
            m->cx = i + pcx; m->cz = j + pcz;
            uint32_t h = (1664525u * (uint32_t)m->cx + 1013904223u) ^ (1664525u * ((uint32_t)m->cz ^ 0xDEADBEEFu) + 1013904223u);
            m->order = count++;
            m->bucket = h ^ (h >> 16);   /* HashMap.hash; masked below */
        }
    while ((uint32_t)count > g_mood.cap / 4 * 3) g_mood.cap *= 2;   /* HashMap.resize at 0.75 load */
    for (int i = 0; i < count; i++) g_mood.vis[i].bucket &= g_mood.cap - 1;
    qsort(g_mood.vis, (size_t)count, sizeof g_mood.vis[0], mood_cmp);
    if (g_mood.ambience_ticks > 0) g_mood.ambience_ticks--;
    /* previousActiveChunkSet.retainAll(visibleChunks); cleared once it holds all of them */
    int64_t keep[MOOD_MAX_CHUNKS];
    int kept = 0;
    for (int i = 0; i < MOOD_SET; i++) {
        int64_t k = g_mood.prev[i];
        if (k == INT64_MIN) continue;
        int cx = (int)(k >> 32), cz = (int)(int32_t)(uint32_t)k;
        if (abs(cx - pcx) <= n && abs(cz - pcz) <= n && kept < MOOD_MAX_CHUNKS) keep[kept++] = k;
    }
    mood_prev_clear();
    if (kept != count) for (int i = 0; i < kept; i++) mood_prev_add(keep[i]);
    int done = 0;
    for (int i = 0; i < count; i++) {
        MoodChunk *m = &g_mood.vis[i];
        int64_t k = mood_key(m->cx, m->cz);
        if (mood_prev_has(k)) continue;
        mood_chunk(w, p, m->cx * 16, m->cz * 16, world_get_chunk_if_loaded(w, m->cx, m->cz));
        mood_prev_add(k);
        if (++done >= 10) return;
    }
}

/* WorldClient.showBarrierParticles: one position in a (2*range)^3 cube around the player gets its block's
 * randomDisplayTick. The positions come from the WorldClient's own World.rand - g_mood.rand here, because this
 * client has a single World where vanilla has a WorldClient beside the server's WorldServer, and drawing 4002
 * values a tick from w->rand would walk the server's random-tick stream away from vanilla's.
 * (The creative barrier-in-hand BARRIER particle is the other half of vanilla's method and is left out.) */
static void show_block_particles(World *w, int px, int py, int pz, int range, JRandom *r) {
    int x = px + jr_next_int_n(&g_mood.rand, range) - jr_next_int_n(&g_mood.rand, range);
    int y = py + jr_next_int_n(&g_mood.rand, range) - jr_next_int_n(&g_mood.rand, range);
    int z = pz + jr_next_int_n(&g_mood.rand, range) - jr_next_int_n(&g_mood.rand, range);
    BState s = world_get_state(w, x, y, z);
    const Block *b = bs_block(s);
    b->cls->random_display_tick(b, s, w, x, y, z, r);
}

/* WorldClient.doVoidFogParticles, the "animateTick" section of Minecraft.runTick. Without it Block.randomDisplayTick
 * is never called at all, which silently kills every ambient particle and ambient sound the blocks emit: liquid
 * drips, torch and furnace smoke, portal and end-rod particles, mycelium spores, redstone ore sparkle, and the
 * water, lava, fire and portal ambience. */
static void world_client_animate_tick(Game *g) {
    World *w = g->world;
    Player *p = g->player;
    if (!w || !p) return;
    JRandom r;                        /* the fresh "new Random()" doVoidFogParticles hands to each block */
    jr_seed(&r, (int64_t)(plat_time() * 1e9));
    int px = floor_i(p->e.posX), py = floor_i(p->e.posY), pz = floor_i(p->e.posZ);
    for (int i = 0; i < 667; i++) {
        show_block_particles(w, px, py, pz, 16, &r);
        show_block_particles(w, px, py, pz, 32, &r);
    }
}

/* SC_TICKLOG=1: once a second, the integrated server tick's cost split by phase (avg and max ms per tick), the
 * way WorldServer's profiler sections split it in vanilla's Shift+F3. Off, each mark is one predictable branch. */
enum { TP_PRE, TP_CHUNKLOAD, TP_PLAYER, TP_CLIENTBLOCKS, TP_WORLDTICK, TP_RANDOM, TP_BLOCKEVENTS, TP_ENTITIES,
       TP_MISC, TP_TILES, TP_ANIMATE, TP_SAVE, TP_UNLOAD, TP_SERVER, TP_COUNT };
/* "server" is server_tick_post: the integrated server's own world tick, entity tracker, chunk map and flush, which
 * is where the whole of the world's work is. The phases above it are the client's own tick - mostly the packets it
 * received. With --server-thread "server" is zero here, because that work is on the server's thread. */
static const char *const TP_NAMES[TP_COUNT] = { "pre", "chunkload", "player", "clientBlocks", "worldTick", "randomTicks",
    "blockEvents", "entities", "adv/stats/cmd", "tileEntities", "animate/particles", "save", "unload", "server" };
static int tp_enabled = -1;
static double tp_last, tp_cur[TP_COUNT], tp_sum[TP_COUNT], tp_max[TP_COUNT], tp_tick_sum, tp_tick_max, tp_window;
static int tp_ticks;
static void tp_mark(int phase) {
    if (!tp_enabled) return;
    double now = plat_time();
    tp_cur[phase] += now - tp_last;
    tp_last = now;
}
/* run_tick_body's last mark may be a long way back (it returns early for a remote world), so the server phase
 * starts its own clock rather than charging the gap to whatever ran before it. */
static void tp_mark_server_start(void) { if (tp_enabled) tp_last = plat_time(); }
static void tp_begin(void) {
    if (tp_enabled < 0) tp_enabled = getenv("SC_TICKLOG") != NULL;
    if (!tp_enabled) return;
    memset(tp_cur, 0, sizeof tp_cur);
    tp_last = plat_time();
}
static void tp_finish(Game *g) {
    if (!tp_enabled) return;
    double total = 0;
    for (int i = 0; i < TP_COUNT; i++) {
        total += tp_cur[i];
        tp_sum[i] += tp_cur[i];
        if (tp_cur[i] > tp_max[i]) tp_max[i] = tp_cur[i];
    }
    tp_tick_sum += total;
    if (total > tp_tick_max) tp_tick_max = total;
    tp_ticks++;
    double now = plat_time();
    if (tp_window == 0) tp_window = now;
    if (now - tp_window < 1.0) return;
    char buf[1024];
    int o = 0;
    for (int i = 0; i < TP_COUNT; i++)
        o += snprintf(buf + o, sizeof buf - (size_t)o, " %s %.2f/%.2f", TP_NAMES[i], tp_sum[i] / tp_ticks * 1e3, tp_max[i] * 1e3);
    log_info("ticktime: %d ticks, avg %.2f max %.2f ms, %d chunks, %d entities | avg/max ms:%s", tp_ticks,
             tp_tick_sum / tp_ticks * 1e3, tp_tick_max * 1e3, g->world ? g->world->chunk_count : 0,
             g->world ? world_entity_count(g->world) : 0, buf);
    memset(tp_sum, 0, sizeof tp_sum);
    memset(tp_max, 0, sizeof tp_max);
    tp_tick_sum = tp_tick_max = 0;
    tp_ticks = 0;
    tp_window = now;
}

static void run_tick_body(Game *g);
/* Minecraft.isGamePaused: a screen that pauses is open, the session is not a real remote server, and the world is
 * not shared to LAN. For a split single player the integrated server is paused with it (IntegratedServer.tick),
 * which is why this is decided before the server's half of the tick rather than inside run_tick_body. */
static int game_pauses(Game *g) {
    if (!g->world || !g->player) return 0;
    if (!g->screen || !g->screen->cls->pauses_game) return 0;
    if (net_active() && !net_is_local()) return 0;
    return !server_lan_public();
}

static void run_tick(Game *g) {
    tp_begin();
    server_set_paused(game_pauses(g));
    /* IntegratedServer.tick reads mc.world.getWorldInfo()'s difficulty and lock every tick */
    if (net_is_local() && g->world) server_set_client_difficulty(g->world->info.difficulty, g->world->info.difficulty_locked);
    /* the integrated server (server.h): incoming packets and NetHandlerPlayServer.update before the world tick,
     * PlayerChunkMap.tick and the flush after it. Both are no-ops while no world is shared to LAN. */
    server_tick_pre(g);
    /* the mods' tick event brackets the client's tick (and the integrated server's too when it has no thread of its
     * own), on this thread; with Lua mods a server thread holds the bus lock across each of its ticks, so a
     * handler here never sees the server's worlds mid-tick (mods.h, THREADING). Both calls return on their first
     * line with no mods loaded. */
    mods_event_tick(0);
    run_tick_body(g);
    tp_mark_server_start();
    server_tick_post(g);
    tp_mark(TP_SERVER);
    mods_event_tick(1);
    tp_finish(g);
}

static void run_tick_body(Game *g) {
    net_tick(g);
    if (g->right_click_delay_timer > 0) g->right_click_delay_timer--;
    if (g->screen && g->screen->cls->tick) g->screen->cls->tick(g->screen, g);
    if (g->world && g->player) tutorial_on_mouse_hover(g);   /* [gui] Minecraft.runTick after getMouseOver */
    if (!g->world || !g->player) { sound_tick(NULL); return; }   /* the menus: MusicTicker + SoundHandler.update */
    Player *p = g->player;
    World *w = g->world;
    /* single player runs through the integrated server too (server.h), so g->world is always a WorldClient and
     * everything below is the client half of Minecraft.runTick.  The world tick, the random ticks, the entities,
     * the autosave, the statistics, the advancements and the gameLoopFunction are the server's, on its own world
     * and (with --server-thread) on its own thread. */
    /* IntegratedServer.getPublic: a world shared to LAN keeps running while the host has a screen open */
    int pauses = game_pauses(g);
    /* EntityPlayerMP.onDeath: the CombatTracker message goes to chat when showDeathMessages is on */
    if (p->dead && !g->death_announced) {
        g->death_announced = 1;
        /* scoreboard team deathMessageVisibility (commands agent): only "always" (or no team) reaches the dying player */
    } else if (!p->dead) {
        g->death_announced = 0;
    }
    if (p->dead && !g->screen) game_display_screen(g, screen_game_over());
    /* Minecraft.runTick: while sleeping the chat-with-Leave-Bed screen (GuiSleepMP) is shown */
    if (!g->screen && p->sleeping) game_display_screen(g, screen_sleep_mp());
    if (!pauses) {
        if (!g->screen) process_key_binds(g);
        if (g->left_click_counter > 0) g->left_click_counter--;
    }
    /* Minecraft.runGameLoop: isGamePaused. Sounds are paused by displayInGameMenu and resumed when the screen closes
     * (game_display_screen), not here. */
    g->is_game_paused = pauses;
    if (g->is_game_paused) return;
    /* MusicTicker.update + SoundHandler.update; getAmbientMusicType asks GuiBossOverlay.shouldPlayEndBossMusic */
    {   /* rendering (rnd): GuiBossOverlay flags drive the music, the sky darkening and the boss fog */
        int boss_flags = net_active() ? net_boss_overlay_flags() : entity_boss_bar(w, &p->e).all_flags;
        sound_set_end_boss_music(boss_flags & 2);
        rw_set_boss_flags(boss_flags);
    }
    sound_tick(&p->e);
    hud_tick(g);
    rw_tick(w, p);
    rw_update_fov(p);
    update_movement_input(g);
    int pcx = floor_i(p->e.posX) >> 4, pcz = floor_i(p->e.posZ) >> 4;
    /* Generating a chunk also populates its neighbours and can cost tens of milliseconds. Load at most once per
     * rendered frame and stop after 10 ms, so a slow frame cannot snowball: the tick catch-up loop below would
     * otherwise run this up to ten times before the next frame is drawn. */
    /* PlayerChunkMap.canGenerateChunks: a spectator loads nothing new unless spectatorsGenerateChunks is set */
    (void)pcx; (void)pcz;
    tp_mark(TP_PRE);
    tp_mark(TP_CHUNKLOAD);
    if (net_player_ready()) {
        player_tick(p);
        rw_spectate_tick(p);   /* rendering (rnd): EntityPlayerMP.onUpdate follows the spectated entity */
        dimension_tick(g);     /* the client half of a portal: the screen warp and the sound */
    }
    tutorial_update(g);              /* [gui] Minecraft.runTick: after updateEntities, before world.tick */
    tp_mark(TP_PLAYER);
    world_client_update_blocks(g);   /* WorldClient.tick -> updateBlocks */
    if (g_mods_tile_tick_hook) g_mods_tile_tick_hook(w);   /* World.updateEntities: the mods' client-side ITickable tiles */
    tp_mark(TP_CLIENTBLOCKS);
    /* WorldClient: the server drives blocks, weather and entities */
    w->info.total_time++;
    if (g_net.daylight_cycle) w->info.world_time++;
    world_calculate_skylight_subtracted(w, 1.0f);
    world_client_animate_tick(g);    /* Minecraft.runTick: "animateTick", just before "particles" */
    particles_tick(w);
    models_tick_animations();
    tp_mark(TP_ANIMATE);
    tp_mark(TP_WORLDTICK);
    tp_mark(TP_RANDOM);
    tp_mark(TP_BLOCKEVENTS);
    tp_mark(TP_ENTITIES);
    tp_mark(TP_MISC);
    tp_mark(TP_TILES);
    tp_mark(TP_SAVE);
    tp_mark(TP_UNLOAD);
    g->ticks++;
}

/* ------------------------------------------------------------------ rendering */
static void render_world(Game *g, float partial) {
    World *w = g->world;
    Player *p = g->player;
    Entity *e = rw_view_entity(p);   /* rendering (rnd): Minecraft.renderViewEntity (spectator camera) */
    /* rendering (rnd): EntityRenderer.renderWorld -> updateLightmap on the first frame after a tick */
    prof_start("lightTex");       /* the Shift+F3 sections of EntityRenderer.renderWorld / renderWorldPass */
    if (rw_lightmap_update_needed()) chunks_set_lightmap(rw_update_lightmap(w, p, partial));
    prof_end();
    prof_start("center");
    prof_end_start("clear");
    glViewport(0, 0, g->display_width, g->display_height);
    glEnable(GL_CULL_FACE);
    rw_update_fog_color(w, p, partial);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    prof_end_start("camera");
    rw_setup_camera(w, p, partial, g->display_width, g->display_height);
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    /* cy is the feet position, as the camera matrix wants; the face-group test needs the eye (getPositionEyes) */
    chunks_set_eye_height(rw_camera_eye_height(p, partial));
    {
        /* setupTerrain(viewEntity, partial, camera, frameCount, mc.player.isSpectator()) and its getViewVector */
        Vec3d look = entity_look(e, partial);
        float sgn = g_options.third_person_view == 2 ? -1.0f : 1.0f;
        chunks_set_view(entity_is_spectator(&p->e), (float)look.x * sgn, (float)look.y * sgn, (float)look.z * sgn);
    }
    Frustum fr;
    prof_end_start("frustum");
    frustum_from_gl(&fr);
    double t_sky0 = plat_time();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_TEXTURE_2D);
    prof_end_start("sky");
    if (g_options.render_distance >= 4) {
        rw_setup_fog(w, p, -1, partial);
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadIdentity();
        {
            float fov = rw_fov(w, p, partial, 1);
            double zn = 0.05, zf = g_options.render_distance * 16 * 2.0, top = zn * tan(fov * M_PI / 360.0);
            double aspect = (double)g->display_width / (double)(g->display_height ? g->display_height : 1);
            glFrustum(-top * aspect, top * aspect, -top, top, zn, zf);
        }
        glMatrixMode(GL_MODELVIEW);
        rw_render_sky(w, p, partial);
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
    }
    static double prof_sky, prof_cloud; static int prof_split = -1;
    if (prof_split < 0) prof_split = getenv("SC_PROFILE_SKY") != NULL;
    if (prof_split) { glFinish(); prof_sky += plat_time() - t_sky0; }
    double t_cl = plat_time();
    rw_setup_fog(w, p, 0, partial);
    glShadeModel(GL_SMOOTH);
    prof_end_start("clouds");
    rw_render_clouds_check(w, p, partial, g->display_width, g->display_height, 0);
    if (prof_split) {
        glFinish();
        prof_cloud += plat_time() - t_cl;
        static int n;
        if (++n % 20 == 0) { log_info("sky %.1f clouds %.1f ms/frame", prof_sky * 50, prof_cloud * 50); prof_sky = prof_cloud = 0; }
    }
    rw_setup_fog(w, p, 0, partial);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glColor4f(1, 1, 1, 1);
    static double prof[8];
    static int profiling = -1, prof_sync = -1;
    if (profiling < 0) profiling = getenv("SC_PROFILE") != NULL;
    /* SC_PROFILE alone attributes GPU time to each bucket by draining the pipeline; with SC_PROFILE_CPU the
     * glFinish calls are left out so the buckets measure what the CPU spends submitting instead. */
    if (prof_sync < 0) prof_sync = profiling && getenv("SC_PROFILE_CPU") == NULL;
    if (profiling) { if (prof_sync) glFinish(); prof[5] += plat_time() - t_sky0; }
    static int prof_frames;
    double t0 = plat_time();
    prof_end_start("updatechunks");
    {
        /* EntityRenderer.updateCameraAndRender: updateChunks gets 1/max(min(debugFPS, limitFramerate), 60)/4 of a
         * second less what the frame has spent already, and runChunkUploads always does at least one upload.
         * Vanilla counts from the start of runGameLoop; here the integrated server ticks on this thread, so the
         * count starts at render_frame instead or a slow server tick would leave terrain one upload a frame. */
        int limit = g_options.max_fps > 0 ? g_options.max_fps : 260;
        int fps = g->fps < limit ? g->fps : limit;
        if (fps < 60) fps = 60;
        double budget = 1.0 / fps / 4.0 - (plat_time() - g_render_start);
        chunks_update(cx, cy, cz, budget > 0.0 ? budget : 0.0);
    }
    double t1 = plat_time();
    glDisable(GL_ALPHA_TEST);
    prof_end_start("terrain");
    int quads = chunks_draw_layer(LAYER_SOLID, cx, cy, cz, &fr);
    /* These glFinish calls only exist to attribute GPU time to the right profile bucket. Outside SC_PROFILE they
     * must not run: each one blocks the CPU until the GPU has drained, so the CPU cannot build the next frame
     * while the GPU works and the whole pipeline runs serially. */
    if (prof_sync) glFinish();
    double t2 = plat_time();
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    int qm = chunks_draw_layer(LAYER_CUTOUT_MIPPED, cx, cy, cz, &fr);
    if (prof_sync) glFinish();
    double t2b = plat_time();
    models_atlas_no_mipmap();   /* rendering (rnd): setBlurMipmap(false, false) around the CUTOUT layer */
    int qc = chunks_draw_layer(LAYER_CUTOUT, cx, cy, cz, &fr);
    models_restore_atlas_filter();
    quads += qm + qc;
    if (prof_sync) glFinish();
    double t3 = plat_time();
    static int prof_quads[3];
    prof_quads[0] += quads - qm - qc; prof_quads[1] += qm; prof_quads[2] += qc;
    prof[0] += t1 - t0; prof[1] += t2 - t1; prof[2] += t2b - t2; prof[3] += t3 - t2b;
    glShadeModel(GL_FLAT);
    glAlphaFunc(GL_GREATER, 0.1f);
    double t4 = plat_time();
    /* rendering (rnd): RenderGlobal.renderEntities draws the entities (items, falling blocks and TNT included) before
     * the tile entities */
    prof_end_start("entities");
    render_world_entities(w, p, partial, &fr);
    render_tile_entities(w, p, partial, &fr);
    if (g_mods_draw_pass_hook) g_mods_draw_pass_hook(MOD_PASS_TILES, partial, 0, 0);   /* the mods' tile renderers */
    if (profiling) {
        if (prof_sync) glFinish();
        prof[4] += plat_time() - t4;
        if (++prof_frames % 20 == 0) {
            log_info("profile/frame ms: update %.1f solid %.1f (%dq) leaves %.1f (%dq) cutout %.1f (%dq) entities %.1f "
                     "sky+clouds %.1f rest+swap %.1f ticks %.1f",
                     prof[0] * 50, prof[1] * 50, prof_quads[0] / 20, prof[2] * 50, prof_quads[1] / 20,
                     prof[3] * 50, prof_quads[2] / 20, prof[4] * 50, prof[5] * 50,
                     (g_prof_frame - prof[0] - prof[1] - prof[2] - prof[3] - prof[4] - prof[5]) * 50,
                     g_prof_ticks * 50);
            g_prof_frame = 0;
            g_prof_ticks = 0;
            memset(prof, 0, sizeof prof);
            memset(prof_quads, 0, sizeof prof_quads);
        }
    }
    if (g->hit.type == HIT_BLOCK && !g_options.hide_gui) {
        glDisable(GL_ALPHA_TEST);
        rw_draw_selection(w, p, &g->hit, partial);
        glEnable(GL_ALPHA_TEST);
    }
    rw_render_debug(w, p, partial);   /* rendering (rnd): DebugRenderer.renderDebug (F3+G chunk borders) */
    prof_end_start("destroyProgress");
    render_block_damage(g, partial);
    rw_setup_fog(w, p, 0, partial);
    prof_end_start("particles");
    particles_render(w, p, partial);
    prof_end_start("weather");
    render_weather(g, partial);
    render_world_border(g, partial);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glAlphaFunc(GL_GREATER, 0.1f);
    glDepthMask(GL_FALSE);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glShadeModel(GL_SMOOTH);
    prof_end_start("translucent");
    quads += chunks_draw_layer(LAYER_TRANSLUCENT, cx, cy, cz, &fr);
    glShadeModel(GL_FLAT);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_FOG);
    prof_end_start("clouds");
    rw_render_clouds_check(w, p, partial, g->display_width, g->display_height, 1);
    /* ForgeHooksClient.dispatchRenderLast: RenderWorldLastEvent, sc.render.world */
    if (g_mods_draw_pass_hook) g_mods_draw_pass_hook(MOD_PASS_WORLD, partial, 0, 0);
    g->debug_fps_quads = quads;
    glClear(GL_DEPTH_BUFFER_BIT);
    prof_end_start("hand");
    render_hand(g, partial);
    prof_end();
}

static void create_world_icon(Game *g);

static void render_frame(Game *g, float partial) {
    glViewport(0, 0, g->display_width, g->display_height);
    if (g->world && g->player) {
        prof_start("mouse");         /* the Shift+F3 sections of EntityRenderer.updateCameraAndRender */
        if (g->in_game_has_focus && !g->screen) {
            int dx, dy;
            plat_mouse_delta(&dx, &dy);
            tutorial_handle_mouse(dx, dy);   /* [gui] EntityRenderer.updateCameraAndRender */
            float f = g_options.mouse_sensitivity * 0.6f + 0.2f;
            float f1 = f * f * f * 8.0f;
            float yaw = (float)dx * f1, pitch = (float)dy * f1 * (g_options.invert_mouse ? -1.0f : 1.0f);
            Entity *e = &g->player->e;
            float op = e->rotationPitch, oy = e->rotationYaw;
            e->rotationYaw = (float)((double)e->rotationYaw + (double)yaw * 0.15);
            e->rotationPitch = (float)((double)e->rotationPitch + (double)pitch * 0.15);
            e->rotationPitch = clampf(e->rotationPitch, -90.0f, 90.0f);
            e->prevRotationPitch += e->rotationPitch - op;
            e->prevRotationYaw += e->rotationYaw - oy;
            if (e->riding) entity_apply_orientation(e->riding, e);   /* [entities] Entity.turn: applyOrientationToEntity */
        }
        prof_end_start("level");
        if (net_active()) rw_set_view_entity(g_net.camera_entity_id);   /* rendering (rnd): SPacketCamera */
        prof_start("pick");
        update_mouse_over(g, partial);
        prof_end();
        post_view_entity(rw_view_entity(g->player));   /* rendering (rnd): setRenderViewEntity -> loadEntityShader */
        render_world(g, partial);
        /* EntityRenderer.updateCameraAndRender takes the world icon here, between renderWorld and the first
         * setupOverlayRendering, so it holds the world alone and not the crosshair, hotbar or chat. */
        create_world_icon(g);
        post_apply(g->display_width, g->display_height);   /* rendering (rnd): ShaderGroup.render before the GUI */
        prof_end_start("gui");
        gui_begin_2d(g);
        /* rendering (rnd): EntityRenderer.renderItemActivation comes before GuiIngame.renderGameOverlay, and
         * EntityRenderer.updateCameraAndRender guards the two together with
         *     if (!this.mc.gameSettings.hideGUI || this.mc.currentScreen != null)
         * so F1 suppresses the whole overlay, not merely the hotbar. That matters beyond tidiness: the vignette,
         * the pumpkin blur and the portal swirl are all inside renderGameOverlay, so with F1 held down vanilla
         * draws none of them. Drawing the vignette anyway darkened the edges of every F1 screenshot, which is
         * exactly how a parity capture gets compared against a frame vanilla never produces. */
        if (!g_options.hide_gui || g->screen) {
            rw_render_item_activation(g->scaled_width, g->scaled_height, partial);
            dimension_render_overlay(g, partial);
            hud_draw(g, partial);   /* GuiIngame.renderGameOverlay, the boss bars and the sidebar included */
            if (key_is_down(&g_options, KB_PLAYERLIST)) net_tab_overlay_draw(g);
            /* RenderGameOverlayEvent.Post(ALL), sc.render.hud */
            if (g_mods_draw_pass_hook) g_mods_draw_pass_hook(MOD_PASS_HUD, partial, g->scaled_width, g->scaled_height);
        }
        prof_end();
    } else {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    if (g->screen) {
        gui_begin_2d(g);
        int mx, my;
        if (!game_script_mouse(&mx, &my)) plat_get_mouse(&mx, &my);
        glClear(GL_DEPTH_BUFFER_BIT);
        g->screen->cls->draw(g->screen, g, mx / g->scale_factor, my / g->scale_factor, partial);
        screen_event(g, GSE_DRAW, mx / g->scale_factor, my / g->scale_factor, 0, partial);
    }
    prof_end_start("toasts");   /* root.toasts, after root.gameRenderer (the game loop ends it) */
    if (g->world && g->player) {
        gui_begin_2d(g);
        toasts_draw(g, partial);
    }
}

void game_screenshot(Game *g) {
    int w = g->display_width, h = g->display_height;
    uint8_t *px = xmalloc((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    uint8_t *flip = xmalloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
        for (int x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
    }
    char dir[1200], path[1300], stamp[64], name[96];
    snprintf(dir, sizeof dir, "%s/screenshots", g->game_dir);
    dir_create(dir);
    time_t t = time(NULL);
    strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", localtime(&t));
    /* [gui] ScreenShotHelper.getTimestampedPNGFileForDirectory: the first free "<stamp>[_n].png" */
    for (int i = 1;; i++) {
        if (i == 1) snprintf(name, sizeof name, "%s.png", stamp);
        else snprintf(name, sizeof name, "%s_%d.png", stamp, i);
        snprintf(path, sizeof path, "%s/%s", dir, name);
        if (!file_exists(path)) break;
    }
    if (png_write(path, flip, w, h)) {
        /* TextComponentString(file name) underlined with ClickEvent(OPEN_FILE, absolute path) */
        char link[160], msg[512];
        snprintf(link, sizeof link, "\xC2\xA7n%s\xC2\xA7r", name);
        snprintf(msg, sizeof msg, "%s", i18n_fmt("screenshot.success", link));
        game_chat(g, "%s", msg);
        const char *at = strstr(msg, link);
        if (at) {
            NetTextEvent ev;
            memset(&ev, 0, sizeof ev);
            ev.start = (int)(at - msg);
            ev.end = ev.start + (int)strlen(link);
            ev.click = NET_CLICK_OPEN_FILE;
            snprintf(ev.value, sizeof ev.value, "%s", path);
            chat_add_events(msg, &ev, 1);
        }
    } else {
        game_chat(g, "%s", i18n_fmt("screenshot.failure", "write error"));
    }
    free(px);
    free(flip);
}

/* ------------------------------------------------------------------ input scripts (automated testing)
 * Lines: "<frame> key <KEYCODE>" | "<frame> keyup <KEYCODE>" | "<frame> down <button>" | "<frame> up <button>" |
 *        "<frame> char <codepoint>" | "<frame> look <yaw> <pitch>" | "<frame> cmd /..." | "<frame> shot <file.png>" |
 *        "<frame> mouse <x> <y>" (window pixels) | "<frame> quit"
 *        developer ops: "wheel <n>", "cheats <0|1>", "pickup <item id>", "sound <event> <dx> <dz>",
 *        "open credits|cmd|struct|cart <x y z>|structhit|carthit|error" (see tests/scripts) */
typedef struct { int frame; char op[16]; char arg[256]; } ScriptLine;
static ScriptLine *script;
static int script_count, script_pos;
static int script_mouse_x = -1, script_mouse_y = -1;

static void script_load(const char *path) {
    size_t n;
    char *text = (char *)file_read(path, &n);
    if (!text) { log_warn("cannot read script %s", path); return; }
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        ScriptLine l = {0};
        if (sscanf(line, "%d %15s %255[^\n]", &l.frame, l.op, l.arg) < 2) continue;
        script = xrealloc(script, sizeof(ScriptLine) * (size_t)(script_count + 1));
        script[script_count++] = l;
    }
    free(text);
}

/* The directory the game was started from. The game runs in its game directory (main, as the vanilla launcher
 * starts it there), and a path given on the command line or in a --script is the user's, relative to where they
 * were: it is resolved against this. */
static char g_launch_dir[1200];

/* path, made absolute in place against the current directory (it is left as it is when that cannot be done) */
static void path_make_absolute(char *path, size_t n) {
#ifdef _WIN32
    char buf[1200];
    if (!_fullpath(buf, path, sizeof buf)) return;
    for (char *q = buf; *q; q++) if (*q == '\\') *q = '/';
    snprintf(path, n, "%s", buf);
#else
    char buf[PATH_MAX];
    if (!realpath(path, buf)) return;
    snprintf(path, n, "%s", buf);
#endif
}

static int path_is_absolute(const char *p) {
    return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':');
}

/* a user's path (a script's "shot", --screenshot), relative to where the game was started */
static const char *launch_path(const char *path, char *buf, size_t n) {
    if (!path || !path[0] || path_is_absolute(path) || !g_launch_dir[0]) return path;
    snprintf(buf, n, "%s/%s", g_launch_dir, path);
    return buf;
}

static void take_screenshot_to(Game *g, const char *path) {
    char at[1500];
    path = launch_path(path, at, sizeof at);
    int w = g->display_width, h = g->display_height;
    uint8_t *px = xmalloc((size_t)w * h * 4), *flip = xmalloc((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    for (int y = 0; y < h; y++) {
        memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
        for (int x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
    }
    png_write(path, flip, w, h);
    free(px);
    free(flip);
}

/* EntityRenderer.updateCameraAndRender: in single player, at most once a second, EntityRenderer.createWorldIcon
 * takes a screenshot, centre-crops it to a square, scales that to 64x64 and writes it to
 * MinecraftServer.getWorldIconFile() (<savedir>/icon.png) - but only once the world is actually drawn
 * (renderedChunks > 10 && hasNoChunkUpdates) and only while isWorldIconSet() is still false. */
static void create_world_icon(Game *g) {
    static double last_attempt;
    if (!g->world || g->world->is_remote || g->world->read_only || !g->world->dir[0]) return;
    double now = plat_time();
    if (now - last_attempt < 1.0) return;
    last_attempt = now;
    char path[1200];
    snprintf(path, sizeof path, "%s/icon.png", g->world->dir);
    if (file_exists(path)) return;                      /* MinecraftServer.isWorldIconSet */
    ChunkStats cs;
    chunks_stats(&cs);
    if (cs.sections_visible <= 10 || cs.sections_built_last != 0) return;
    int w = g->display_width, h = g->display_height;
    if (w <= 0 || h <= 0) return;
    uint8_t *px = xmalloc((size_t)w * h * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    int side = w < h ? w : h, ox = (w - side) / 2, oy = (h - side) / 2;
    uint8_t *ico = xmalloc(64 * 64 * 4);
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 64; x++) {
            int sx = ox + x * side / 64;
            int sy = oy + (63 - y) * side / 64;         /* glReadPixels reads bottom-up */
            const uint8_t *s = px + ((size_t)sy * (size_t)w + (size_t)sx) * 4;
            uint8_t *d = ico + ((size_t)y * 64 + (size_t)x) * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
        }
    }
    if (!png_write(path, ico, 64, 64)) log_warn("Couldn't save auto screenshot");
    free(ico);
    free(px);
}

/* The script op "settle": hold the script until the world is actually on screen. A script's frames advance with
 * the frame counter, not with the world, so on a loaded machine a shot can be taken while the terrain is still
 * being generated - the frame renders sky, HUD and the held item and nothing else, which reads as a rendering bug
 * and has been reported as one more than once. Waiting for a stable number of visible sections removes that whole
 * class of false result. */
static int script_settle_sections = -1;   /* sections wanted, -1 = not waiting */
static int script_settle_deadline;        /* frame at which to give up */
static int script_settle_stable;          /* consecutive checks with the visible count unchanged */
static int script_settle_last = -1;       /* the previous check's visible-section count */
static int script_settle_started;         /* the frame the wait began on */
static int script_frame_shift;            /* how far the waits have pushed the rest of the script */

/* The script op "wait <seconds>": hold the script for that much wall-clock time. A script's own unit is frames,
 * which is exactly the wrong unit for a measurement - a faster build reaches frame 14000 sooner and so measures a
 * shorter stretch of world - so every timed arm of a comparison is bounded with this instead, and the arms then
 * cover the same seconds of the same travel whatever their frame rate. */
static double script_wait_until;          /* plat_time to resume at, 0 = not waiting */
static int script_wait_started;           /* the frame the wait began on */

static int script_waiting(int frame) {
    if (script_wait_until == 0.0) return 0;
    if (plat_time() < script_wait_until) return 1;
    script_wait_until = 0.0;
    script_frame_shift += frame - script_wait_started;   /* the rest of the script keeps its own spacing */
    return 0;
}

static int script_settling(int frame) {
    if (script_settle_sections < 0) return 0;
    ChunkStats cs;
    chunks_stats(&cs);
    /* "stopped changing" rather than "nothing built this second": the software rasteriser runs at a few frames
     * a second, so a large world always has a build in flight and a zero-builds test would never come true. */
    if (cs.sections_visible >= script_settle_sections && cs.sections_visible == script_settle_last) script_settle_stable++;
    else script_settle_stable = 0;
    script_settle_last = cs.sections_visible;
    if (script_settle_stable >= 3) {
        log_info("script: world settled at frame %d (%d sections visible)", frame, cs.sections_visible);
        script_settle_sections = -1;
        script_frame_shift += frame - script_settle_started;   /* the rest of the script keeps its own spacing */
        return 0;
    }
    if (frame >= script_settle_deadline) {
        log_warn("script: settle gave up at frame %d (%d sections visible, wanted %d) - the run continues, but a "
                 "screenshot now may show an unfinished world", frame, cs.sections_visible, script_settle_sections);
        script_settle_sections = -1;
        script_frame_shift += frame - script_settle_started;
        return 0;
    }
    return 1;
}

/* Ops that do nothing without a world open. A script's frames are counted, and opening a world takes wall time,
 * so on a fast build (headless runs at a thousand frames a second) "5 cheats 1" and "6 cmd gamemode 3" can both
 * fire before the world exists - and used to be dropped in silence, leaving the run in the wrong game mode at the
 * wrong place while every later op succeeded. The script now waits for the world instead, and says so if it never
 * arrives rather than going on to photograph the wrong thing. */
static int op_needs_world(const char *op) {
    return !strcmp(op, "cmd") || !strcmp(op, "cheats") || !strcmp(op, "pickup") || !strcmp(op, "sound") ||
           !strcmp(op, "settle") || !strcmp(op, "look") || !strcmp(op, "key") || !strcmp(op, "keyup");
}

static int script_world_wait_started = -1;   /* the frame the wait began on, -1 = not waiting */

static void script_run(Game *g, int frame) {
    if (script_waiting(frame)) return;
    if (script_settling(frame)) return;
    while (script_pos < script_count && script[script_pos].frame + script_frame_shift <= frame) {
        ScriptLine *l = &script[script_pos];
        if (!g->world && op_needs_world(l->op)) {
            if (script_world_wait_started < 0) script_world_wait_started = frame;
            if (frame - script_world_wait_started < 6000) return;    /* hold the script, keep the op */
            log_warn("script: no world opened after %d frames, running \"%s %s\" anyway - it will do nothing",
                     frame - script_world_wait_started, l->op, l->arg);
        }
        if (script_world_wait_started >= 0) {
            script_frame_shift += frame - script_world_wait_started;   /* later ops keep their spacing */
            log_info("script: world open at frame %d, resuming", frame);
            script_world_wait_started = -1;
        }
        script_pos++;
        log_info("script frame %d: %s %s", frame, l->op, l->arg);
        Event ev;
        memset(&ev, 0, sizeof ev);
        int mx = script_mouse_x >= 0 ? script_mouse_x : g->display_width / 2;
        int my = script_mouse_y >= 0 ? script_mouse_y : g->display_height / 2;
        /* key / keyup also hold the key for the F3 combos' modifier checks (Shift+F3, Alt+F3, F3+C) */
        if (!strcmp(l->op, "wait")) {     /* wait <seconds>: hold the script for that much wall-clock time */
            double secs = atof(l->arg);
            if (secs > 0.0) {
                script_wait_until = plat_time() + secs;
                script_wait_started = frame;
                if (script_waiting(frame)) return;
            }
        }
        else if (!strcmp(l->op, "settle")) {   /* settle [sections] [timeout frames]: wait for the world to be drawn */
            int need = 1, timeout = 3000;
            sscanf(l->arg, "%d %d", &need, &timeout);
            script_settle_sections = need > 0 ? need : 1;
            script_settle_deadline = frame + (timeout > 0 ? timeout : 3000);
            script_settle_stable = 0;
            script_settle_last = -1;
            script_settle_started = frame;
            if (script_settling(frame)) return;
        }
        else if (!strcmp(l->op, "key")) {
            ev.type = EV_KEY_DOWN; ev.key = atoi(l->arg);
            if (ev.key > 0 && ev.key < 256) script_keys_held[ev.key] = 1;
            handle_event(g, &ev);
        }
        else if (!strcmp(l->op, "keyup")) {
            ev.type = EV_KEY_UP; ev.key = atoi(l->arg);
            if (ev.key > 0 && ev.key < 256) script_keys_held[ev.key] = 0;
            handle_event(g, &ev);
        }
        else if (!strcmp(l->op, "f3")) {   /* rendering (rnd): "f3 <KEYCODE>" = the key with F3 held (F3+G, F3+B) */
            ev.type = EV_KEY_DOWN; ev.key = atoi(l->arg);
            script_f3_held = 1; handle_event(g, &ev); script_f3_held = 0;
            ev.type = EV_KEY_UP; handle_event(g, &ev);
        }
        else if (!strcmp(l->op, "char")) { ev.type = EV_CHAR; ev.chr = (uint32_t)atoi(l->arg); handle_event(g, &ev); }
        else if (!strcmp(l->op, "down")) { ev.type = EV_MOUSE_DOWN; ev.key = atoi(l->arg); if (ev.key >= 0 && ev.key < 8) script_buttons_held[ev.key] = 1; ev.x = mx; ev.y = my; if (!g->screen) g->in_game_has_focus = 1; handle_event(g, &ev); }   /* a screen's click is its own: forcing focus under one would let a click that closes it fall through to the world, which setIngameFocus's leftClickCounter prevents */
        else if (!strcmp(l->op, "up")) { ev.type = EV_MOUSE_UP; ev.key = atoi(l->arg); if (ev.key >= 0 && ev.key < 8) script_buttons_held[ev.key] = 0; ev.x = mx; ev.y = my; handle_event(g, &ev); }
        else if (!strcmp(l->op, "mouse")) { sscanf(l->arg, "%d %d", &script_mouse_x, &script_mouse_y); }
        else if (!strcmp(l->op, "look") && g->player) {
            float yaw, pitch;
            if (sscanf(l->arg, "%f %f", &yaw, &pitch) == 2) {
                g->player->e.rotationYaw = g->player->e.prevRotationYaw = yaw;
                g->player->e.rotationPitch = g->player->e.prevRotationPitch = pitch;
            }
        }
        else if (!strcmp(l->op, "cmd")) run_command_as_operator(g, l->arg);
        else if (!strcmp(l->op, "shot")) take_screenshot_to(g, l->arg);
        else if (!strcmp(l->op, "quit")) g->running = 0;
        else if (!strcmp(l->op, "stall")) {   /* stall <seconds>: block the client's thread, as a long frame would */
            double until = plat_time() + atof(l->arg);
            while (plat_time() < until) plat_sleep_ms(50);
        }
        else if (!strcmp(l->op, "wheel")) { ev.type = EV_MOUSE_WHEEL; ev.wheel = atoi(l->arg); handle_event(g, &ev); }
        else if (!strcmp(l->op, "cheats") && g->world) {
            g->world->info.allow_commands = atoi(l->arg) != 0;
            server_set_allow_commands(atoi(l->arg) != 0);   /* the split world's real WorldInfo is the server's */
        }
        else if (!strcmp(l->op, "pickup") && g->player) {   /* gives 3 of an item id, as if picked up */
            ItemStack st = stack_make(atoi(l->arg), 3, 0);
            if (!player_add_item(g->player, &st)) stack_free(&st);
        }
        else if (!strcmp(l->op, "sound") && g->player) {    /* "sound <event> <dx> <dz>": a sound beside the player */
            char name[128] = "";
            float dx = 0.0f, dz = 0.0f;
            sscanf(l->arg, "%127s %f %f", name, &dx, &dz);
            sound_play_at(name, SC_NEUTRAL, (float)g->player->e.posX + dx, (float)g->player->e.posY, (float)g->player->e.posZ + dz, 1.0f, 1.0f);
        }
        else if (!strcmp(l->op, "open")) {                  /* opens a screen that has no key of its own */
            char what[32] = "";
            int a = 0, b = 0, c = 0;
            sscanf(l->arg, "%31s %d %d %d", what, &a, &b, &c);
            Screen *s = NULL;
            if (!strcmp(what, "credits")) s = screen_win_game(a, NULL);
            else if (!strcmp(what, "cmd")) s = screen_container(30, a, b, c);
            else if (!strcmp(what, "struct")) s = screen_container(31, a, b, c);
            else if (!strcmp(what, "structhit")) s = screen_container(31, g->hit.x, g->hit.y, g->hit.z);
            else if (!strcmp(what, "carthit") && g->hit.entity) s = screen_container(104, g->hit.entity->id, 0, 0);
            else if (!strcmp(what, "cart")) s = screen_container(104, a, b, c);
            else if (!strcmp(what, "error")) s = screen_error(i18n("selectWorld.unable_to_load"), "Test message");
            if (s) game_display_screen(g, s);
        }
    }
}

int game_script_mouse(int *x, int *y) {
    if (script_mouse_x < 0) return 0;
    *x = script_mouse_x; *y = script_mouse_y;
    return 1;
}

/* SC_STREAMLOG=1: once a wall-clock second, how far the world has got. This is the responsiveness instrument -
 * the question it answers is "how long until the view is finished", which no frame-rate figure can answer, and it
 * is the one the travelling case is judged by. One line a second:
 *
 *   stream: t 12.0s fps 181 vis 2301/67600 built 31 chunks 4225 gen 8 (18.4ms) disk 0 (0.0ms) recv 8
 *           | provider 41ms/s (populate 22)
 *
 * t counts from the first frame drawn with a world open, vis/built are ChunkStats (the sections the visibility
 * walk reaches and the meshes swapped in this second), chunks is the client world's loaded count, gen/disk are
 * world.c's counters - chunks generated and chunks read off the region files in that second, with the wall time
 * each took - recv is the chunks the client took off the wire, and provider is the whole of world_get_chunk with
 * the part of it that is Chunk.populate beside it. A settled world reads "built 0" with vis and chunks unchanged;
 * the second that first happens is the time to a playable view.
 *
 * The provider figure is the one that says whether the chunk provider is the bottleneck: with the server on its
 * own thread it has 1000 ms of wall clock in every second, and a number far below that means the budget and not
 * the work is what is holding the world back. */
static void stream_log(Game *g) {
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("SC_STREAMLOG") != NULL;
    if (!enabled || !g->world) return;
    static double t0, window, cpu0;
    double now = plat_time();
    if (t0 == 0.0) { t0 = now; window = now; cpu0 = net_thread_cpu_seconds(); return; }
    if (now - window < 1.0) return;
    double cpu = net_thread_cpu_seconds(), client_cpu = (cpu - cpu0) / (now - window);
    cpu0 = cpu;
    window = now;
    ChunkStats cs;
    chunks_stats(&cs);
    int gen = 0, disk = 0;
    double gen_s = 0, disk_s = 0;
    world_stream_counters(&gen, &disk, &gen_s, &disk_s);
    double pop_s = 0, load_s = 0;
    world_stream_phases(&pop_s, &load_s);
    int nocol = 0, unbuilt = 0, inflight = 0, qdepth = 0;
    chunks_frontier(&nocol, &unbuilt, &inflight, &qdepth);
    log_info("stream: t %.2fs fps %d vis %d/%d built %d chunks %d gen %d (%.1fms) disk %d (%.1fms) recv %d "
             "| provider %.0fms/s (populate %.0f) | nocol %d unbuilt %d inflight %d q %d | client cpu %.0f ms/s",
             now - t0, g->fps, cs.sections_visible, cs.sections_total, g->debug_chunk_updates,
             g->world->chunk_count, gen, gen_s * 1e3, disk, disk_s * 1e3, world_stream_stub_count(),
             load_s * 1e3, pop_s * 1e3, nocol, unbuilt, inflight, qdepth, client_cpu * 1e3);
}

/* SC_FRAMELOG: once a second, the distribution of frame-to-frame intervals (what the eye sees, which an averaged
 * FPS counter hides) and the worst frame's chunk-renderer phases. SC_FRAMELOG=2 also logs every frame over twice
 * the median as it happens. */
static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}
static void frame_log(double frame_start, double render, double swap) {
    static int enabled = -1;
    if (enabled < 0) { const char *e = getenv("SC_FRAMELOG"); enabled = e ? atoi(e) ? atoi(e) : 1 : 0; }
    if (!enabled) return;
    static double prev = -1, t_window, dts[4096], rts[4096], worst_render, swap_sum;
    static int n;
    static ChunkTiming worst;
    ChunkTiming ct;
    chunks_timing(&ct);
    if (prev >= 0 && n < 4096) {
        double dt = frame_start - prev;
        rts[n] = render;
        swap_sum += swap;
        dts[n++] = dt;
        if (render > worst_render) { worst_render = render; worst = ct; }
        if (enabled >= 2 && n > 8) {
            static double med = 0.0;
            if (med > 0 && render + swap > med * 2.0)
                log_info("frame spike: render+swap %.2f ms (running mean %.2f): render %.2f swap %.2f | update %.2f (collect %.2f free %.2f "
                         "cols %.2f [drop %.2f x%d] scan %.2f queue %.2f) walk %.2f list %.2f draw %.2f uploads %d repack %d/%d",
                         (render + swap) * 1e3, med * 1e3, render * 1e3, swap * 1e3, ct.update * 1e3, ct.u_collect * 1e3,
                         ct.u_free * 1e3, ct.u_cols * 1e3, ct.u_drop * 1e3, ct.dropped, ct.u_scan * 1e3, ct.u_queue * 1e3, ct.walk * 1e3, ct.list * 1e3,
                         ct.draw * 1e3, ct.uploads, ct.repacks_cpu, ct.repacks);
            med = med > 0 ? med * 0.95 + (render + swap) * 0.05 : render + swap;
        }
    }
    prev = frame_start;
    if (t_window == 0) t_window = frame_start;
    if (frame_start - t_window >= 1.0 && n > 0) {
        qsort(dts, (size_t)n, sizeof(double), cmp_double);
        qsort(rts, (size_t)n, sizeof(double), cmp_double);
        double sum = 0, rsum = 0;
        for (int i = 0; i < n; i++) { sum += dts[i]; rsum += rts[i]; }
        int i99 = (n * 99) / 100 < n ? (n * 99) / 100 : n - 1;
        double p50 = dts[n / 2], p99 = dts[i99];
        int spikes = 0;
        for (int i = 0; i < n; i++) spikes += dts[i] > p50 * 2.0;
        log_info("frametime: %d frames avg %.2f p50 %.2f p99 %.2f max %.2f ms, %d over 2x median | render avg %.2f "
                 "p50 %.2f p99 %.2f max %.2f, swap avg %.2f | worst render: update %.2f walk %.2f list %.2f draw %.2f "
                 "(collect %.2f free %.2f cols %.2f [drop %.2f x%d] scan %.2f queue %.2f) "
                 "uploads %d repack %d/%d (walks %d) | runs %d in %d regions",
                 n, sum / n * 1e3, p50 * 1e3, p99 * 1e3, dts[n - 1] * 1e3, spikes, rsum / n * 1e3, rts[n / 2] * 1e3,
                 rts[i99] * 1e3, rts[n - 1] * 1e3, swap_sum / n * 1e3,
                 worst.update * 1e3, worst.walk * 1e3, worst.list * 1e3, worst.draw * 1e3, worst.u_collect * 1e3, worst.u_free * 1e3,
                 worst.u_cols * 1e3, worst.u_drop * 1e3, worst.dropped, worst.u_scan * 1e3, worst.u_queue * 1e3, worst.uploads, worst.repacks_cpu, worst.repacks, ct.walks, ct.runs, ct.regions);
        n = 0;
        worst_render = 0;
        swap_sum = 0;
        t_window = frame_start;
    }
}

/* ------------------------------------------------------------------ main */
/* The root holds resources/ (default resources imported from the client jar) and assets/ (the asset index). */
/* Where resources/ and assets/ live. Not static: the dedicated server build (server_main.c) has its own main()
 * and needs the same search. */
void game_find_root(char *out, size_t n, const char *argv0) {
    const char *candidates[] = {".", "..", "../..", NULL};
    for (int i = 0; candidates[i]; i++) {
        char probe[1200];
        snprintf(probe, sizeof probe, "%s/resources/index.txt", candidates[i]);
        if (file_exists(probe)) { snprintf(out, n, "%s", candidates[i]); return; }
        snprintf(probe, sizeof probe, "%s/assets/indexes/1.12.json", candidates[i]);
        if (file_exists(probe)) { snprintf(out, n, "%s", candidates[i]); return; }
    }
    /* relative to the executable */
    char exe[1024];
    snprintf(exe, sizeof exe, "%s", argv0);
    for (char *p = exe + strlen(exe); p > exe; p--) if (*p == '/' || *p == '\\') { *p = 0; break; }
    snprintf(out, n, "%s/..", exe);
}

/* OpenBSD: restrict the process once the window, the GL context and the audio device are up and every run-time
 * path is resolved. Off OpenBSD every call below is a no-op. The promise list and the reasoning behind each
 * promise are in src/sandbox.c; the game's own paths are here, because only main knows them.
 *
 *   root       resources/ and assets/, read-only - nothing writes under the root.
 *   game_dir   saves/, resourcepacks/, options.txt, screenshots/, crash-reports/, debug/, servers.dat. Created
 *              first: on a first run it does not exist yet, and unveil of a missing path fails with ENOENT.
 *   shot_arg   --screenshot names a file that is written at the end of the run; its directory has to be in.
 *
 * --script is not unveiled: script_load has already read the whole file by the time this runs. --import-jar
 * never reaches here, it exits from main long before. */
static void drop_privileges(const Game *g, const char *shot_arg) {
    sandbox_unveil(g->root, "r");
    sandbox_unveil_dir(g->game_dir);
    if (shot_arg) sandbox_unveil_parent(shot_arg);
    sandbox_lock(plat_is_headless());
}

/* ------------------------------------------------------------------ the command line
 * One table for the three things that have to agree: what --help prints, what a missing argument is reported
 * against, and what counts as a known option. The parser below is still a plain if-chain over the same names -
 * adding an option there means adding a row here, or --help stops being the truth.
 *   name  the long option, or NULL for a group heading (the heading is in help)
 *   alt   a short alias, or NULL
 *   args  the argument placeholders, "" when the option takes none
 * The environment variables are deliberately not here: there are a dozen and a half of them, all for development,
 * and slopcraft(6) has the room to say what each one does. */
static const struct cli_option {
    const char *name, *alt, *args, *help;
} CLI_OPTIONS[] = {
    { NULL, NULL, NULL, "Directories" },
    { "--root",       NULL, "DIR",       "directory holding resources/ and assets/ (default: found beside the executable)" },
    { "--gamedir",    NULL, "DIR",       "game directory: saves/, resourcepacks/, options.txt (default: <root>/1.12.2)" },
    { "--import-jar", NULL, "JAR",       "copy the default resources out of a vanilla 1.12.2 client jar into" },
    { NULL,           NULL, NULL,        "  <root>/resources, then exit; needed once before the first run" },
    { NULL, NULL, NULL, "Startup" },
    { "--no-mods",    NULL, "",          "do not load <gamedir>/mods; the client is then exactly vanilla" },
    { "--world",      NULL, "NAME",      "open the save <gamedir>/saves/NAME instead of the main menu" },
    { "--new-world",  NULL, "NAME SEED", "create a world with that folder name and numeric seed, and open it" },
    { "--exec",       NULL, "COMMAND",   "run a command as operator once the world is open (repeatable, up to 16)" },
    { "--look",       NULL, "YAW PITCH", "initial view direction in degrees; positive pitch looks down" },
    { "--username",   NULL, "NAME",      "name sent when joining a server (default: Player)" },
    { "--no-server-thread", NULL, "",    "tick the integrated server from the frame loop instead of on a thread" },
    { NULL,           NULL, NULL,        "  of its own, which is the default (also SC_SERVER_THREAD=0). Single" },
    { NULL,           NULL, NULL,        "  player always runs through the server; this only moves its clock." },
    { NULL, NULL, NULL, "Window" },
    { "--width",      NULL, "N",         "window width in pixels (default: 854)" },
    { "--height",     NULL, "N",         "window height in pixels (default: 480)" },
#ifdef SC_TTY
    { "--tty-mode",   NULL, "MODE",      "terminal colour: auto, truecolor, 256 or ascii (default: auto)" },
    { "--tty-size",   NULL, "COLSxROWS", "draw on that many terminal cells instead of asking the terminal" },
    { "--tty-render", NULL, "WxH",       "render at that resolution and box-filter it down to the cells" },
    { NULL,           NULL, NULL,        "  (default: 320x240 widened to the terminal's shape; 854x480 is" },
    { NULL,           NULL, NULL,        "  the smoothest and about five times the cost)" },
#endif
#ifdef SC_DRM
    { "--drm-list",      NULL, "",         "list the DRM cards, connectors and modes, then exit" },
    { "--drm-device",    NULL, "PATH",     "use that card instead of scanning /dev/dri/card0..7" },
    { "--drm-connector", NULL, "NAME",     "drive that connector: HDMI-A-1, eDP-1, ... (default: first connected)" },
    { "--drm-mode",      NULL, "WxH[@HZ]", "use that video mode instead of the one the display prefers" },
    { "--drm-render",    NULL, "WxH",      "software build only: render at that size and scale it to the mode" },
    { "--drm-keyboard",  NULL, "PATH",     "read the keyboard from that device node instead of finding one" },
    { "--drm-mouse",     NULL, "PATH",     "read the mouse from that device node instead of finding one" },
#endif
    { NULL, NULL, NULL, "Automation" },
    { "--connect",    NULL, "ADDR",      "join a multiplayer server on start (\"host\", \"host:port\")" },
    { "--script",     NULL, "FILE",      "run a frame-timed input script" },
    { "--frames",     NULL, "N",         "quit after N frames, logging an fps line each second" },
    { "--screenshot", NULL, "FILE",      "write a PNG of the final frame of a --frames run" },
    { "--no-show",    NULL, "",          "render into a window that is never shown, fronted, focused or given" },
    { NULL,           NULL, NULL,        "  the mouse: a benchmark run on the real driver that takes nothing" },
    { NULL,           NULL, NULL,        "  from the screen (Windows only; use --script, there is no input)" },
    { NULL, NULL, NULL, "Information" },
    { "--help",       "-h", "",          "print this help and exit" },
    { "--version",    "-V", "",          "print the build identifier and exit" },
};
enum { CLI_OPTION_COUNT = (int)(sizeof CLI_OPTIONS / sizeof CLI_OPTIONS[0]) };

/* argv[0] without its directory or .exe suffix, for the usage lines */
static const char *prog_name(const char *argv0) {
    static char buf[128];
    const char *base = argv0 && argv0[0] ? argv0 : "slopcraft";
    for (const char *p = base; *p; p++) if (*p == '/' || *p == '\\') base = p + 1;
    if (!base[0]) return "slopcraft";
    snprintf(buf, sizeof buf, "%s", base);
    size_t n = strlen(buf);
    if (n > 4 && !strcmp(buf + n - 4, ".exe")) buf[n - 4] = 0;
    return buf;
}

static const struct cli_option *cli_find(const char *arg) {
    for (int i = 0; i < CLI_OPTION_COUNT; i++) {
        const struct cli_option *o = &CLI_OPTIONS[i];
        if (o->name && (!strcmp(arg, o->name) || (o->alt && !strcmp(arg, o->alt)))) return o;
    }
    return NULL;
}

static void print_usage(const char *prog) {
    printf("Usage: %s [option ...]\n", prog);
    printf("       %s --import-jar minecraft-1.12.2-client.jar\n", prog);
    printf("\nA reimplementation of the Minecraft 1.12.2 client in C99. With no options it opens the\n");
    printf("main menu on the saves and settings in <root>/1.12.2.\n");
    for (int i = 0; i < CLI_OPTION_COUNT; i++) {
        const struct cli_option *o = &CLI_OPTIONS[i];
        if (!o->name) {                      /* a heading, or a continuation line for the row above */
            if (o->help[0] == ' ') printf("  %-22s  %s\n", "", o->help + 2);
            else printf("\n%s:\n", o->help);
            continue;
        }
        char left[64];
        if (o->alt) snprintf(left, sizeof left, "%s, %s", o->alt, o->name);
        else snprintf(left, sizeof left, "%s", o->name);
        if (o->args[0]) {
            size_t n = strlen(left);
            snprintf(left + n, sizeof left - n, " %s", o->args);
        }
        printf("  %-22s  %s\n", left, o->help);
    }
    printf("\nThe development environment variables (SC_PROFILE, SC_FRAMELOG, SC_NO_OCCLUSION and the\n");
    printf("rest), the game directory layout and the script operations are in slopcraft(6).\n");
}

/* mods.h: the client half of sc.gui.open and sc.player.change_dimension. Kept here rather than in mods.c so that
 * the mod loader does not link against the GUI and the dimension code, which test_mods does not have. */
Screen *screen_mod_container(Game *g, int index);   /* gui_containers.c */
void game_change_dimension(Game *g, int dim);      /* dimension.c */
void sv_change_dimension(ServerPlayer *sp, int dim);  /* server_players.c (server_internal.h) */

static int game_open_mod_gui(int index) {
    Screen *s = screen_mod_container(&g_game, index);
    if (!s) return 0;
    game_display_screen(&g_game, s);
    return 1;
}

/* The travel belongs to the server: with the client/server split mandatory, the client's World is a
 * WorldClient with no save directory of its own, so game_change_dimension - the old single-player path -
 * cannot open the new dimension and says so ("Could not open dimension N"). EntityPlayerMP.changeDimension is
 * the one that works, and the host has an ordinary loopback connection now, so it applies to him too. */
static int game_mod_change_dimension(int dim) {
    ServerPlayer *sp;
    if (!g_game.world) return 0;
    sp = sv_player_by_name(g_net.username[0] ? g_net.username : "Player");
    if (sp) {
        if (sp->p && sp->p->e.world && sp->p->e.world->dimension == dim) return 0;
        sv_change_dimension(sp, dim);
        return 1;
    }
    if (g_game.world->dimension == dim) return 0;
    game_change_dimension(&g_game, dim);
    return 1;
}

/* The dedicated server build (-DSC_SERVER) has its own main(), in server_main.c. game.c is still linked there -
 * the server uses g_game, game_chat, the world session helpers and the hooks above - so the client's main is
 * renamed out of the way rather than dropped, and nothing in that build calls it. */
#ifdef SC_SERVER
#define main slopcraft_client_main
#endif
/* SC_TIMELOG=1: the wall-clock seconds since main() at each step of the start-up, and at the first frames */
static double g_startup_t0;
static void startup_mark(const char *what) {
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("SC_TIMELOG") != NULL;
    if (enabled) log_info("startup: %s at %.2f s", what, plat_time() - g_startup_t0);
}

int main(int argc, char **argv) {
    Game *g = &g_game;
    g_startup_t0 = plat_time();
    thread_guard_set_client();     /* util.h: everything client-side belongs to this thread (SC_THREADGUARD=1) */
    memset(g, 0, sizeof *g);
    const char *world_arg = NULL, *root_arg = NULL, *shot_arg = NULL;
    const char *gamedir_arg = NULL, *new_world_arg = NULL, *new_seed_arg = NULL, *import_arg = NULL;
    const char *connect_arg = NULL;
    const char *exec_args[16];
    int exec_count = 0;
    float look_yaw = 0, look_pitch = 0;
    int have_look = 0;
    int frames_arg = 0, width = 854, height = 480;
    const char *script_arg = NULL;
    const char *prog = prog_name(argv[0]);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--world") && i + 1 < argc) world_arg = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root_arg = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames_arg = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) shot_arg = argv[++i];
        else if (!strcmp(argv[i], "--no-show")) plat_set_no_show(1);
#ifdef SC_TTY
        else if (!strcmp(argv[i], "--tty-mode") && i + 1 < argc) tty_set_mode(argv[++i]);
        else if (!strcmp(argv[i], "--tty-size") && i + 1 < argc) tty_set_size(argv[++i]);
        else if (!strcmp(argv[i], "--tty-render") && i + 1 < argc) tty_set_render(argv[++i]);
#endif
#ifdef SC_DRM
        else if (!strcmp(argv[i], "--drm-list")) drm_set_list();
        else if (!strcmp(argv[i], "--drm-device") && i + 1 < argc) drm_set_device(argv[++i]);
        else if (!strcmp(argv[i], "--drm-connector") && i + 1 < argc) drm_set_connector(argv[++i]);
        else if (!strcmp(argv[i], "--drm-mode") && i + 1 < argc) drm_set_mode(argv[++i]);
        else if (!strcmp(argv[i], "--drm-render") && i + 1 < argc) drm_set_render(argv[++i]);
        else if (!strcmp(argv[i], "--drm-keyboard") && i + 1 < argc) drm_set_keyboard(argv[++i]);
        else if (!strcmp(argv[i], "--drm-mouse") && i + 1 < argc) drm_set_mouse(argv[++i]);
#endif
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) width = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) height = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--exec") && i + 1 < argc) {
            if (exec_count < 16) exec_args[exec_count++] = argv[++i];
            else { i++; log_warn("--exec: at most 16 commands, ignoring '%s'", argv[i]); }   /* not a usage error */
        }
        /* the script is loaded after the loop, not here: --help has to be able to print and exit without a file
         * named earlier on the line having been read first */
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) script_arg = argv[++i];
        else if (!strcmp(argv[i], "--gamedir") && i + 1 < argc) gamedir_arg = argv[++i];
        else if (!strcmp(argv[i], "--import-jar") && i + 1 < argc) import_arg = argv[++i];
        else if (!strcmp(argv[i], "--new-world") && i + 2 < argc) { new_world_arg = argv[++i]; new_seed_arg = argv[++i]; }
        else if (!strcmp(argv[i], "--connect") && i + 1 < argc) connect_arg = argv[++i];
        else if (!strcmp(argv[i], "--look") && i + 2 < argc) { look_yaw = (float)atof(argv[++i]); look_pitch = (float)atof(argv[++i]); have_look = 1; }
        /* net.minecraft.client.main.Main's --username: the launcher owns the session name in vanilla, so it arrives
         * on the command line. Without it the name is "Player", which a server that knows the account under another
         * spelling will refuse. */
        else if (!strcmp(argv[i], "--username") && i + 1 < argc) net_set_username(argv[++i]);
        else if (!strcmp(argv[i], "--no-mods")) mods_disable();
        else if (!strcmp(argv[i], "--server-thread")) game_set_server_thread(1);       /* the default; kept so
                                                                                          * old command lines work */
        else if (!strcmp(argv[i], "--no-server-thread")) game_set_server_thread(0);
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { print_usage(prog); return 0; }
        else if (!strcmp(argv[i], "--version") || !strcmp(argv[i], "-V")) {
            printf("SlopCraft %s %dbit\n", SLOPCRAFT_BUILD, (int)(sizeof(void *) * 8));
            return 0;
        }
        /* Anything left is either an option nobody knows or a known one whose arguments are missing - the tests
         * above all carry an "i + n < argc" guard, so a truncated line falls through to here rather than reading
         * past the end. Diagnose to stderr and exit non-zero; starting the game on a misspelt flag would silently
         * do the wrong thing, and with --gamedir that means the wrong saves. */
        else {
            const struct cli_option *o = cli_find(argv[i]);
            if (o && o->args[0]) fprintf(stderr, "%s: '%s' needs its argument: %s %s\n", prog, argv[i], o->name, o->args);
            else if (argv[i][0] == '-') fprintf(stderr, "%s: unknown option '%s'\n", prog, argv[i]);
            else fprintf(stderr, "%s: unexpected argument '%s' (options start with --)\n", prog, argv[i]);
            fprintf(stderr, "Try '%s --help' for the list of options.\n", prog);
            return 2;
        }
    }
    if (script_arg) script_load(script_arg);
    if (!g_net.username[0]) {
        const char *env = getenv("SLOPCRAFT_USERNAME");
        if (env && env[0]) net_set_username(env);
    }
    if (root_arg) snprintf(g->root, sizeof g->root, "%s", root_arg);
    else game_find_root(g->root, sizeof g->root, argv[0]);
    snprintf(g_http_java_root, sizeof g_http_java_root, "%s", g->root);   /* https: the JRE's cacerts (net_http.c) */
    /* one-time setup: copy the default resources out of the vanilla client jar, then exit */
    if (import_arg) return assets_import_jar(import_arg, g->root) ? 0 : 1;
    if (gamedir_arg) snprintf(g->game_dir, sizeof g->game_dir, "%s", gamedir_arg);
    else snprintf(g->game_dir, sizeof g->game_dir, "%s/1.12.2", g->root);
    /* The game runs in its game directory, as the vanilla launcher starts it there: a Forge mod that writes to a
     * relative path (JourneyMap's journeymap/, Mixin's .mixin.out/, a mod's config/) writes into the game
     * directory, not wherever the game was started from. The engine's own paths are all under the root or the
     * game directory, which are made absolute first; a user's path from the command line or a script is resolved
     * against the directory the game was started in (launch_path). */
    path_make_absolute(g->root, sizeof g->root);
    dir_create_all(g->game_dir);
    path_make_absolute(g->game_dir, sizeof g->game_dir);
    snprintf(g_launch_dir, sizeof g_launch_dir, ".");
    path_make_absolute(g_launch_dir, sizeof g_launch_dir);
    static char shot_abs[1500];
    if (shot_arg) shot_arg = launch_path(shot_arg, shot_abs, sizeof shot_abs);
#ifdef _WIN32
    if (_chdir(g->game_dir) != 0)
#else
    if (chdir(g->game_dir) != 0)
#endif
        log_warn("could not change to the game directory %s", g->game_dir);
    char opt_path[1300];
    snprintf(opt_path, sizeof opt_path, "%s/options.txt", g->game_dir);
    options_load(&g_options, opt_path);
    log_info("SlopCraft starting, game directory %s", g->game_dir);

    /* The mods load first: they register blocks and items, and blocks_init / item_init are where those
     * registrations are turned into real Block and Item objects. Nothing happens here without a mods directory. */
    /* The two client-side entry points the mod loader needs but must not link against directly (mods.h): opening
     * a mod screen and sending the player to another dimension. Assigned before mods_init so a mod's own init can
     * already use them. */
    g_mods_open_gui_impl = game_open_mod_gui;
    g_mods_change_dimension_impl = game_mod_change_dimension;
    mods_init(g->game_dir);
    startup_mark("lua mods loaded");
    blocks_init();
    item_init();
    startup_mark("blocks and items");
    /* [forge] Loader.loadMods, between the registries existing and the resources being read: mod discovery,
     * construction, pre-initialisation and the registry events. Does nothing at all in a build without FORGE, and
     * nothing on a machine with no mods or no Java. */
    if (!assets_init(g->root))
        fatal("no default resources under %s/resources: import them once with --import-jar <minecraft-1.12.2-client.jar>",
              g->root);
    assets_set_game_dir(g->game_dir);   /* --gamedir: level:// and server-resource-packs/ live under it */
    startup_mark("assets");
    /* The window and its GL context before the Forge mods load, as Minecraft.init creates the display before FML's
     * beginMinecraftLoading: a mod's constructor or pre-initialisation may make GL objects (a sky's vertex buffer,
     * a texture) and expects the context to be there. */
    if (!plat_init("Minecraft 1.12.2", width, height)) fatal("could not create a window");
    plat_set_vsync(g_options.vsync);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    plat_swap_buffers();
    startup_mark("window");
    forge_bridge_register();
    forge_boot(g->root, g->game_dir);
    startup_mark("forge boot");
    resourcepacks_init(g);            /* [gui] ResourcePackRepository: the packs selected in options.txt stack on top */
    i18n_load(g_options.lang);        /* LanguageManager first: Minecraft.isUnicode decides the GUI scale */
    startup_mark("resource packs and language");
    /* The headless build takes over neither the screen nor the speakers: the sound engine runs exactly as usual
     * (events are still resolved, scheduled and mixed, so the "sound" script op and the sound code paths are
     * exercised), but no output device is opened, so a scripted run in the background stays silent - and a machine
     * with no display very likely has no sound card either. Started this early because it needs only the resources,
     * and opening the device (on a thread of its own, sound.c) then overlaps the window, the models and the mods. */
    if (plat_is_headless()) sound_init_offline();
    else sound_init(g->root);
    startup_mark("sound");
    /* (the window came before the mods: the atlas's stitch asks the driver for its largest usable texture, which
     * needs a context to ask, as in Minecraft.init) */
    plat_get_size(&g->display_width, &g->display_height);
    update_scaled(g);
    g->focused = 1;
    /* The stitch and the bake, once. Vanilla's Minecraft.init stitches and bakes as it registers the ModelManager,
     * and Forge 1.12's finishMinecraftLoading no longer reloads the resources after the mods' init and post-init
     * (fml.reloadResourcesOnStart). The engine pulls a Forge mod's quads out of its models at bake time rather than
     * drawing them lazily as Forge does, so with Forge mods the one pass comes after their init and post-init: what
     * a mod only has from a reload listener it registers there (IndustrialCraft's quads) is in it. */
    int forge_late = forge_mod_count() > 0;
    models_set_mipmap_levels(g_options.mipmap_levels);   /* TextureMap.setMipmapLevels, before the stitch */
    if (!forge_late) {
        if (!models_init()) fatal("model loading failed");
        startup_mark("models");
        item_models_init();
        models_upload_atlas(g_options.mipmap_levels);
        startup_mark("item models and atlas");
    }
    forge_finish_loading();           /* [forge] init, IMC, post-init, load complete */
    startup_mark("forge finish loading");
    if (forge_late) {
        if (!models_init()) fatal("model loading failed");
        item_models_init();
        models_upload_atlas(g_options.mipmap_levels);
        startup_mark("models, item models and atlas (after the Forge mods)");
    }
    mods_start(g);                    /* the Lua mods' "ready" phase, for the same reason */
    startup_mark("lua mods ready");
    rw_init();
    startup_mark("world renderer");
    biome_colors_init();
    font_init(gui_is_unicode());      /* FontRenderer.setUnicodeFlag(Minecraft.isUnicode()) */
    startup_mark("colours and font");
    commands_init();                  /* also registers the command block and sign click command hooks */
    startup_mark("commands");
    g_event_hooks.ctx = g;
    g_event_hooks.play_sound = hook_play_sound;
    g_event_hooks.play_event = hook_play_event;
    g_event_hooks.spawn_particle = hook_particle;
    g_client_hooks.ctx = g;
    g_client_hooks.open_container = hook_open_container;
    g_client_hooks.open_sign_editor = hook_open_sign;
    g_client_hooks.status_message = hook_status;
    g_client_hooks.change_dimension = hook_dimension;
    glEnable(GL_TEXTURE_2D);
    glShadeModel(GL_SMOOTH);
    glClearDepth(1.0);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.1f);
    glCullFace(GL_BACK);
    if (g_options.fullscreen) plat_set_fullscreen(1);
    drop_privileges(g, shot_arg);
    startup_mark("engine ready");

    if (new_world_arg) {
        if (!game_create_world(g, new_world_arg, new_world_arg, atoll(new_seed_arg), 0, "default")) log_warn("could not create world");
        world_arg = NULL;
        for (int i = 0; g->world && i < exec_count; i++) run_command_as_operator(g, exec_args[i]);
    }
    if (world_arg && !connect_arg) {
        if (!game_load_world(g, world_arg)) log_warn("could not load world '%s'", world_arg);
        for (int i = 0; g->world && i < exec_count; i++) run_command_as_operator(g, exec_args[i]);
        if (g->player && have_look) {
            g->player->e.rotationYaw = g->player->e.prevRotationYaw = look_yaw;
            g->player->e.rotationPitch = g->player->e.prevRotationPitch = look_pitch;
        }
    }
    if (connect_arg) {
        /* GuiMultiplayer's direct connect, from the command line: useful for driving two instances against each
         * other over loopback, which is how the integrated server (server.h) is tested. */
        char host[256];
        int port = NET_DEFAULT_PORT;
        net_parse_address(connect_arg, host, sizeof host, &port);
        net_connect(g, host, port);
    } else if (!g->world) game_display_screen(g, screen_main_menu());
    startup_mark(g->world ? "world open" : "main menu");

    g->running = 1;
    double last = plat_time();
    g->fps_time = last;
    int frame = 0;
    while (g->running) {
        prof_start("root");         /* the Shift+F3 profiler sections follow Minecraft.runGameLoop's */
        Event ev;
        while (plat_poll_event(&ev)) handle_event(g, &ev);
        prof_start("scheduledExecutables");
        net_poll(g);                /* Minecraft.runGameLoop: the queued packet tasks, every frame before the ticks */
        mods_client_frame();        /* and what the mods' server-side handlers queued for this side (mods.h) */
        prof_end();
        double now = plat_time();
        g->tick_accum += (now - last) * 20.0;
        last = now;
        /* Timer.updateTimer: at most 10 ticks of backlog, the rest is dropped. The integrated server is on this
         * thread (vanilla gives it its own, so a slow server tick never holds up a client frame), which makes the
         * vanilla "run every elapsed tick before rendering" rule freeze the picture for up to ten slow ticks in a
         * row. So a frame runs the ticks it owes only while they fit in TICK_FRAME_BUDGET (the first always runs);
         * the rest stay owed and run in the next frames, with a frame drawn between them. The tick rate is still 20 Hz
         * whenever the ticks and the frames fit in the time; when they do not, the game falls behind, as an
         * overloaded vanilla server does ("Can't keep up!"). */
        if (g->tick_accum > 10.0) {
            static double last_warn = -1e9;
            if (g->world && !g->is_game_paused && now - last_warn >= 15.0) {   /* MinecraftServer.run: every 15 s at most */
                log_warn("Can't keep up! Is the server overloaded? Running %.0fms or %.0f ticks behind",
                         g->tick_accum * 50.0, g->tick_accum);
                last_warn = now;
            }
            g->tick_accum = 10.0;
        }
        double t_ticks = plat_time();
        prof_start("tick");
        {
            enum { TICK_FRAME_BUDGET_MS = 25 };
            static double tick_cost = 0.0;   /* running estimate of one tick, seconds */
            int ran = 0;
            while (g->tick_accum >= 1.0) {
                double spent = plat_time() - t_ticks;
                if (ran > 0 && spent + tick_cost > TICK_FRAME_BUDGET_MS / 1000.0) break;
                double t0 = plat_time();
                run_tick(g);
                double dt = plat_time() - t0;
                tick_cost = tick_cost > 0.0 ? tick_cost * 0.8 + dt * 0.2 : dt;
                g->tick_accum -= 1.0;
                ran++;
            }
        }
        prof_end();
        g_prof_ticks += plat_time() - t_ticks;
        /* ticks still owed: draw the newest tick's state rather than extrapolating past it */
        g->partial = g->is_game_paused ? 0.0f : g->tick_accum < 1.0 ? (float)g->tick_accum : 1.0f;
        if (script_count) script_run(g, frame);
        g->frame_id++;
        double t_frame = plat_time();
        g_render_start = t_frame;
        prof_start("render");
        prof_start("display");
        prof_end();
        prof_end_start("gameRenderer");   /* render_frame moves on to root.toasts itself */
        render_frame(g, g->partial);
        prof_end_start("sound");
        sound_update(g->player ? &g->player->e : NULL, g->partial);
        prof_end();
        prof_end();                 /* root: the pie chart reads the sections here, then a second root follows */
        gui_profiler_frame(g);      /* Minecraft.displayDebugInfo (Shift+F3) */
        prof_start("root");
        prof_start("display_update");
        double t_swap = plat_time();
        plat_swap_buffers();
        mods_lock_turn_end();       /* mods.h: the frame is on screen, the server may have the bus lock back */
        prof_end();
        g_prof_frame += plat_time() - t_frame;
        frame_log(now, t_swap - t_frame, plat_time() - t_swap);
        stream_log(g);
        gui_frame_timer_mark();     /* Minecraft.frameTimer.addFrame, for the Alt+F3 lagometer */
        frame++;
        if (frame == 1) startup_mark("first frame");
        g->frame_counter++;
        if (plat_time() - g->fps_time >= 1.0) {
            g->fps = g->frame_counter;
            g->frame_counter = 0;
            g->debug_chunk_updates = chunks_take_updated_count();   /* RenderChunk.renderChunksUpdated, reset */
            if (frames_arg) {
                ChunkStats cs;
                chunks_stats(&cs);
                log_info("fps %d, sections %d/%d visible, built %d, quads %d", g->fps, cs.sections_visible, cs.sections_total, cs.sections_built_last, cs.quads);
            }
            g->fps_time = plat_time();
        }
        if (frames_arg && frame >= frames_arg) {
            if (shot_arg) {
                render_frame(g, g->partial);
                int w = g->display_width, h = g->display_height;
                uint8_t *px = xmalloc((size_t)w * h * 4);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
                uint8_t *flip = xmalloc((size_t)w * h * 4);
                for (int y = 0; y < h; y++) {
                    memcpy(flip + (size_t)y * w * 4, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
                    for (int x = 0; x < w; x++) flip[((size_t)y * w + x) * 4 + 3] = 255;
                }
                png_write(shot_arg, flip, w, h);
                free(px); free(flip);
            }
            g->running = 0;
        }
        if (g_options.max_fps < 260 && !g_options.vsync) {
            double target = 1.0 / (double)(g->world ? g_options.max_fps : 30);
            double spent = plat_time() - now;
            prof_start("fpslimit_wait");
            if (spent < target) plat_sleep_ms((int)((target - spent) * 1000.0));
            prof_end();
        }
        prof_end();                 /* root */
    }
    if (net_active()) net_disconnect(g, NULL);
    /* Minecraft.shutdownMinecraftApplet -> loadWorld(null): the world belongs to the integrated server, and
     * stopping it is what saves it (the client's world above is a WorldClient). */
    if (server_is_running()) server_stop();
    if (g->world) {
        sb_close();             /* the client's scoreboard mirror */
        chunks_shutdown();
        maps_free(g->world);
        world_close(g->world);
    }
    options_save(&g_options, opt_path);
    forge_shutdown();
    sound_shutdown();
    mods_shutdown();
    plat_shutdown();
    return 0;
}
