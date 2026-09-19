/* game.c - Minecraft.java: startup, runGameLoop/runTick, input dispatch, click handling, world session management,
 * and EntityRenderer.updateCameraAndRender / renderWorldPass orchestration. */
#include "game.h"
#include "gui.h"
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
#include "render_tile.h"
#include "maps.h"
#include "advancements.h"
#include "commands.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

Game g_game;

static double g_prof_frame;      /* SC_PROFILE: wall time of render_frame + buffer swap, summed over 20 frames */
static double g_prof_ticks;      /* SC_PROFILE: wall time spent in run_tick (world ticks, chunk loading, saving) */

void world_tick_entities(World *w);
void world_random_ticks(World *w, int pcx, int pcz, int radius);
void world_free_entities(World *w);
void player_wake_up(Player *p);
void render_entities(World *w, Player *p, float partial, const Frustum *f);
void render_world_entities(World *w, Player *viewer, float partial, const Frustum *f);
void render_hand(Game *g, float partial);
void render_block_damage(Game *g, float partial);
void render_weather(Game *g, float partial);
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
    if (g_options.force_unicode_font && scale % 2 != 0 && scale != 1) scale--;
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

void game_display_screen(Game *g, Screen *s) {
    if (g->screen) {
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
    (void)ctx; (void)w; (void)except;
    sound_play_at(sound, category, (float)x, (float)y, (float)z, vol, pitch);
}

void sound_play_ui(const char *name, float pitch) { sound_play_at(name, SC_MASTER, 0, 0, 0, 0.25f, pitch); }

void parrot_set_partying_near(World *w, int x, int y, int z, int partying);   /* mobs_passive2.c */

static void hook_play_event(void *ctx, struct World *w, struct Entity *except, int type, int x, int y, int z, int data) {
    (void)ctx; (void)except;
    /* RenderGlobal.playEvent (subset with sounds + particles) */
    const char *snd = NULL;
    float vol = 1.0f, pitch = 1.0f;
    JRandom *r = &w->rand;
    switch (type) {
    case 1000: snd = "block.dispenser.dispense"; break;
    case 1001: snd = "block.dispenser.fail"; pitch = 1.2f; break;
    case 1002: snd = "block.dispenser.launch"; pitch = 1.2f; break;
    case 1003: snd = "entity.endereye.launch"; pitch = 1.2f; break;
    case 1004: snd = "entity.firework.shoot"; pitch = 1.2f; break;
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
    case 1018: snd = "entity.blaze.shoot"; vol = 2.0f; pitch = (jr_next_float(r) - jr_next_float(r)) * 0.2f + 1.0f; break;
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
    if (snd) sound_play_at(snd, SC_BLOCKS, x + 0.5f, y + 0.5f, z + 0.5f, vol, pitch);
}

static void hook_particle(void *ctx, struct World *w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {
    (void)ctx;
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

static void hook_status(void *ctx, Player *p, const char *key, int action_bar) {
    Game *g = ctx;
    (void)p;
    if (action_bar) {
        snprintf(g->title_overlay, sizeof g->title_overlay, "%s", i18n(key));
        g->title_overlay_time = 60;
    } else {
        game_chat(g, "%s", i18n(key));
    }
}

void game_change_dimension(Game *g, int dim);
void dimension_tick(Game *g);
void dimension_render_overlay(Game *g, float partial);

static int pending_dimension = -2;

static void hook_dimension(void *ctx, Entity *e, int dim) {
    Game *g = ctx;
    /* end portals call this from inside the entity update; switch worlds after the tick completes */
    if (e == &g->player->e) pending_dimension = dim;
}

static void on_block_change(void *ctx, int x, int y, int z, BState o, BState n, int flags) {
    (void)ctx; (void)o; (void)n; (void)flags;
    chunks_mark_dirty(x, y, z, x, y, z);
}

static void on_light_change(void *ctx, int x, int y, int z) {
    (void)ctx;
    chunks_mark_dirty(x, y, z, x, y, z);
}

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

static void start_session(Game *g, World *w) {
    g->world = w;
    w->game = g;
    w->on_block_change = on_block_change;
    w->on_light_change = on_light_change;
    w->listener_ctx = g;
    g->player = player_create(w);
    Player *p = g->player;
    player_set_game_type(p, w->info.game_type);
    if (w->info.player) {
        player_load(p, w->info.player);
        int gt = (int)nbt_int(w->info.player, "playerGameType", w->info.game_type);
        player_set_game_type(p, gt);
        if (nbt_get(nbt_get(w->info.player, "abilities"), "flying")) p->is_flying = (int)nbt_int(nbt_get(w->info.player, "abilities"), "flying", 0) && p->allow_flying;
    } else {
        player_spawn_at_world_spawn(p);
    }
    RenderSettings rs = render_settings();
    chunks_init(w, &rs);
    rw_set_nether_brightness(w->dimension);
    int pcx = floor_i(p->e.posX) >> 4, pcz = floor_i(p->e.posZ) >> 4;
    world_request_chunks(w, pcx, pcz, 2, 100);
    g->ticks = 0;
    g->autosave_timer = 0;
    g->chat_count = 0;
    advancements_load(g);
    player_load_recipe_book(p, w->info.player);
    player_load_vehicle(p, w->info.player);
    stats_load(g);
    game_display_screen(g, NULL);
}

int game_load_world(Game *g, const char *folder) {
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
    World *w = world_open(dir, 0);
    if (!w) return 0;
    /* the player may have saved in the Nether or the End */
    int dim = w->info.player ? (int)nbt_int(w->info.player, "Dimension", 0) : 0;
    if (dim == -1 || dim == 1) {
        w->read_only = 1;
        world_close(w);
        w = world_open(dir, dim);
        if (!w) return 0;
    }
    snprintf(g->world_folder, sizeof g->world_folder, "%s", folder);
    start_session(g, w);
    return 1;
}

int game_create_world_with(Game *g, const char *folder, const char *name, const WorldSettings *ws) {
    char dir[1400];
    snprintf(dir, sizeof dir, "%s/saves", g->game_dir);
    dir_create(dir);
    snprintf(dir, sizeof dir, "%s/saves/%s", g->game_dir, folder);
    World *w = world_create_with(dir, name, ws);
    if (!w) return 0;
    snprintf(g->world_folder, sizeof g->world_folder, "%s", folder);
    start_session(g, w);
    return 1;
}

int game_create_world(Game *g, const char *folder, const char *name, int64_t seed, int game_type, const char *generator) {
    WorldSettings ws = {seed, game_type, 0, game_type == 1, 1, 0, generator, ""};
    return game_create_world_with(g, folder, name, &ws);
}

static void save_player_into_level(Game *g) {
    World *w = g->world;
    if (!w->info.raw) return;
    Nbt *data = nbt_get(w->info.raw, "Data");
    if (!data) return;
    nbt_add(data, player_save(g->player, "Player"));
}

static void world_client_reset(void);

void game_leave_world(Game *g) {
    if (!g->world) return;
    world_client_reset();
    stat_add(g->player, "stat.leaveGame", 1);
    advancements_save(g);
    stats_save(g);
    save_player_into_level(g);
    player_remove_vehicle_on_logout(g->player);
    chunks_shutdown();
    particles_clear();
    World *w = g->world;
    g->world = NULL;
    Player *p = g->player;
    g->player = NULL;
    world_save_all(w);          /* entities are written into their chunks before they are freed */
    maps_free(w);
    world_free_entities(w);
    world_close(w);
    player_free(p);
    game_display_screen(g, screen_main_menu());
}

/* ------------------------------------------------------------------ commands */
/* --script and --exec are developer tools: they run with operator permission even in a world without cheats */
static void run_command_as_operator(Game *g, const char *line) {
    if (!g->world) return;
    int saved = g->world->info.allow_commands;
    g->world->info.allow_commands = 1;
    game_run_command(g, line);
    if (g->world) g->world->info.allow_commands = saved;
}

void game_run_command(Game *g, const char *line) {
    Player *p = g->player;
    if (!p) return;
    if (net_active()) { net_send_chat(line); return; }
    /* CommandHandler.executeCommand with the vanilla permission rules (src/commands.c) */
    commands_execute(g, line[0] == '/' ? line + 1 : line);
}

/* ------------------------------------------------------------------ clicking (Minecraft.clickMouse etc.) */
static double reach(Player *p) { return p->is_creative ? 5.0 : 4.5; }

static void update_mouse_over(Game *g, float partial) {
    Player *p = g->player;
    Vec3d eye = entity_eye_pos(&p->e, partial);
    Vec3d look = entity_look(&p->e, partial);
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
    Entity *target = world_ray_trace_entities(g->world, &p->e, eye, end, block_dist, &hit_pos);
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
        if (p->game_type != 3) player_attack_entity(p, g->hit.entity);
        if (net_active()) net_send_use_entity(g->hit.entity->id, 1, 0, 0, 0, 0);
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
    for (int hand = 0; hand < 2; hand++) {
        ItemStack *st = hand ? &p->offhand : player_held(p);
        if (g->hit.type == HIT_ENTITY && g->hit.entity) {
            if (net_active()) net_send_use_entity(g->hit.entity->id, 0, hand, 0, 0, 0);
            if (player_interact_entity(p, g->hit.entity, hand)) { player_swing_arm(p); return; }
        }
        if (g->hit.type == HIT_BLOCK) {
            int before = st->count;
            int r = player_use_item_on_block(p, g->hit.x, g->hit.y, g->hit.z, g->hit.face, g->hit.hit, hand);
            if (r) {
                player_swing_arm(p);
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
static void handle_key_in_game(Game *g, int key) {
    Player *p = g->player;
    if (key == KEY_ESCAPE) { display_in_game_menu(g); return; }
    if (plat_key_down(KEY_F3)) {
        switch (key) {
        case KEY_A: chunks_settings_changed(&(RenderSettings){g_options.render_distance, g_options.ao, g_options.fancy_graphics, g_options.mipmap_levels, 1}); game_chat(g, "[Debug]: Reloading all chunks"); return;
        case KEY_H: g_options.advanced_tooltips = !g_options.advanced_tooltips; game_chat(g, "[Debug]: Advanced tooltips: %s", g_options.advanced_tooltips ? "shown" : "hidden"); return;
        case KEY_N: player_set_game_type(p, p->game_type == 3 ? 1 : 3); return;
        default: break;
        }
    }
    if (key == KEY_F1) g_options.hide_gui = !g_options.hide_gui;
    if (key == KEY_F3) g_options.show_debug_info = !g_options.show_debug_info;
    if (key == g_options.keys[KB_TOGGLE_PERSPECTIVE].code) g_options.third_person_view = (g_options.third_person_view + 1) % 3;
    if (key == g_options.keys[KB_SCREENSHOT].code) game_screenshot(g);
    if (key == g_options.keys[KB_FULLSCREEN].code) { g_options.fullscreen = !g_options.fullscreen; plat_set_fullscreen(g_options.fullscreen); }
    for (int i = 0; i < 9; i++) {
        if (key != g_options.keys[KB_HOTBAR_1 + i].code) continue;
        if (p->game_type == 3) gui_spectator_hotbar_selected(i);   /* GuiSpectator.onHotbarSelected */
        else p->current_item = i;
    }
}

static void process_key_binds(Game *g) {
    Player *p = g->player;
    while (key_is_pressed(&g_options, KB_TOGGLE_PERSPECTIVE)) {}
    while (key_is_pressed(&g_options, KB_INVENTORY)) {
        /* PlayerControllerMP.isRidingHorse: EntityPlayerSP.sendHorseInventory instead of GuiInventory */
        if (p->e.riding && horse_open_inventory(p->e.riding, &p->e)) continue;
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
    while (key_is_pressed(&g_options, KB_CHAT)) game_display_screen(g, screen_chat(""));
    if (!g->screen && key_is_pressed(&g_options, KB_COMMAND)) game_display_screen(g, screen_chat("/"));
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
        }
        break;
    case EV_FOCUS:
        g->focused = ev->focused;
        if (!ev->focused && g->world && !g->screen && g_options.pause_on_lost_focus) display_in_game_menu(g);
        if (!ev->focused) set_ingame_not_focus(g);
        break;
    case EV_KEY_DOWN:
        if (g->screen) {
            if (g->screen->cls->key) g->screen->cls->key(g->screen, g, ev->key, 0);
            if (ev->key == KEY_F11) { g_options.fullscreen = !g_options.fullscreen; plat_set_fullscreen(g_options.fullscreen); }
        } else if (g->world) {
            if (!ev->repeat) {
                keys_set_state(&g_options, ev->key, 1);
                keys_on_press(&g_options, ev->key);
                handle_key_in_game(g, ev->key);
            }
        }
        break;
    case EV_KEY_UP:
        keys_set_state(&g_options, ev->key, 0);
        break;
    case EV_CHAR:
        if (g->screen && g->screen->cls->key) g->screen->cls->key(g->screen, g, 0, ev->chr);
        break;
    case EV_MOUSE_DOWN:
        if (g->screen) {
            int mx = ev->x / g->scale_factor, my = ev->y / g->scale_factor;
            if (g->screen->cls->mouse_down) g->screen->cls->mouse_down(g->screen, g, mx, my, ev->key);
        } else if (g->world) {
            if (!g->in_game_has_focus) { set_ingame_focus(g); break; }
            keys_set_state(&g_options, ev->key - 100, 1);
            /* Minecraft.runTickMouse: the middle button opens the spectator menu while spectating */
            if (g->player && g->player->game_type == 3 && ev->key == MOUSE_MIDDLE) gui_spectator_middle_click();
            else keys_on_press(&g_options, ev->key - 100);
        }
        break;
    case EV_MOUSE_UP:
        keys_set_state(&g_options, ev->key - 100, 0);
        if (g->screen && g->screen->cls->mouse_up) g->screen->cls->mouse_up(g->screen, g, ev->x / g->scale_factor, ev->y / g->scale_factor, ev->key);
        break;
    case EV_MOUSE_WHEEL:
        if (g->screen) {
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
/* IntegratedServer: the player list view distance is the render distance, clamped to 3..32 by
 * PlayerChunkMap.setPlayerViewRadius, so at render distance 2 the server still loads (and ticks entities in) 3 chunks */
static int server_view_distance(void) {
    int r = g_options.render_distance;
    return r < 3 ? 3 : r > 32 ? 32 : r;
}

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
    mi->sneak = !g->screen && key_is_down(&g_options, KB_SNEAK);
    if (mi->sneak) {
        mi->move_strafe = (float)((double)mi->move_strafe * 0.3);
        mi->move_forward = (float)((double)mi->move_forward * 0.3);
    }
    p->sprint_key_down = !g->screen && key_is_down(&g_options, KB_SPRINT);
    if (player_is_hand_active(p)) { mi->move_strafe *= 0.2f; mi->move_forward *= 0.2f; }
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

static void run_tick(Game *g) {
    net_tick(g);
    if (g->right_click_delay_timer > 0) g->right_click_delay_timer--;
    if (g->screen && g->screen->cls->tick) g->screen->cls->tick(g->screen, g);
    if (!g->world || !g->player) { sound_tick(NULL); return; }   /* the menus: MusicTicker + SoundHandler.update */
    Player *p = g->player;
    World *w = g->world;
    int remote = w->is_remote;
    int pauses = g->screen && g->screen->cls->pauses_game && !net_active();
    /* EntityPlayerMP.onDeath: the CombatTracker message goes to chat when showDeathMessages is on */
    if (p->dead && !g->death_announced) {
        g->death_announced = 1;
        if (!remote && gamerule_int(w, "showDeathMessages", 1)) {
            char msg[256];
            entity_death_message(&p->e, msg, sizeof msg);
            if (msg[0]) game_chat(g, "%s", msg);
        }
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
    sound_set_end_boss_music((net_active() ? net_boss_overlay_flags() : entity_boss_bar(w, &p->e).all_flags) & 2);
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
    int may_load = p->game_type != 3 || gamerule_int(w, "spectatorsGenerateChunks", 1);
    if (!remote && may_load && g->chunk_req_frame != g->frame_id) {
        g->chunk_req_frame = g->frame_id;
        world_request_chunks_budget(w, pcx, pcz, server_view_distance(), 2, 0.010);
    }
    /* player first (client), then the integrated server world tick */
    if (!remote || net_player_ready()) {
        player_tick(p);
        if (!remote) maps_tick_player(p);
        dimension_tick(g);
        if (g->world != w) return;   /* nether portal switched worlds */
    }
    world_client_update_blocks(g);   /* WorldClient.tick -> updateBlocks (client side, also in single player) */
    if (remote) {
        /* WorldClient: the server drives blocks, weather and entities */
        w->info.total_time++;
        if (g_net.daylight_cycle) w->info.world_time++;
        world_calculate_skylight_subtracted(w, 1.0f);
        particles_tick(w);
        models_tick_animations();
        chunks_set_lightmap(rw_update_lightmap(w, p, 1.0f));
        g->ticks++;
        return;
    }
    if (p->sleeping && p->sleep_timer >= 100 && w->skylight_subtracted >= 4) {
        int64_t day = w->info.world_time + 24000;
        w->info.world_time = day - day % 24000;
        player_wake_up(p);
    }
    world_tick(w);
    world_random_ticks(w, pcx, pcz, 8);
    world_tick_entities(w);
    advancements_tick(g);
    stats_tick(g);
    commands_tick(g);                 /* gameLoopFunction */
    tile_furnaces_tick(w);
    tile_entities_tick(w);
    particles_tick(w);
    models_tick_animations();
    chunks_set_lightmap(rw_update_lightmap(w, p, 1.0f));
    if (pending_dimension != -2) {
        int d = pending_dimension;
        pending_dimension = -2;
        game_change_dimension(g, d);
        return;
    }
    /* Autosave a slice at a time (vanilla queues chunk writes on the server thread): writing every loaded chunk in
     * one tick stalls the frame for as long as the write takes. The sweep continues on later ticks. */
    if (g->saving) {
        world_save_incremental(w, 0.004);
        if (w->save_cursor == 0) g->saving = 0;      /* sweep finished (level.dat written by the last pass) */
    } else if (++g->autosave_timer >= 900) {
        g->autosave_timer = 0;
        g->saving = 1;
        save_player_into_level(g);
        maps_save_all(w);
        advancements_save(g);
        stats_save(g);
    }
    if (g->ticks % 20 == 0) world_unload_far_chunks(w, pcx, pcz, server_view_distance() + 2);
    g->ticks++;
}

/* ------------------------------------------------------------------ rendering */
static void render_world(Game *g, float partial) {
    World *w = g->world;
    Player *p = g->player;
    Entity *e = &p->e;
    glViewport(0, 0, g->display_width, g->display_height);
    glEnable(GL_CULL_FACE);
    rw_update_fog_color(w, p, partial);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    rw_setup_camera(w, p, partial, g->display_width, g->display_height);
    double cx = e->lastTickPosX + (e->posX - e->lastTickPosX) * partial;
    double cy = e->lastTickPosY + (e->posY - e->lastTickPosY) * partial;
    double cz = e->lastTickPosZ + (e->posZ - e->lastTickPosZ) * partial;
    Frustum fr;
    frustum_from_gl(&fr);
    double t_sky0 = plat_time();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_TEXTURE_2D);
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
    rw_setup_fog(w, p, 0, partial);
    glShadeModel(GL_SMOOTH);
    if (cy + e->eyeHeight < 128.0) rw_render_clouds(w, p, partial);
    rw_setup_fog(w, p, 0, partial);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glColor4f(1, 1, 1, 1);
    static double prof[8];
    if (getenv("SC_PROFILE")) { glFinish(); prof[5] += plat_time() - t_sky0; }
    static int prof_frames;
    double t0 = plat_time();
    chunks_update(cx, cy, cz, 0.008);
    double t1 = plat_time();
    glDisable(GL_ALPHA_TEST);
    int quads = chunks_draw_layer(LAYER_SOLID, cx, cy, cz, &fr);
    glFinish();
    double t2 = plat_time();
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    int qm = chunks_draw_layer(LAYER_CUTOUT_MIPPED, cx, cy, cz, &fr);
    glFinish();
    double t2b = plat_time();
    int qc = chunks_draw_layer(LAYER_CUTOUT, cx, cy, cz, &fr);
    quads += qm + qc;
    glFinish();
    double t3 = plat_time();
    static int prof_quads[3];
    prof_quads[0] += quads - qm - qc; prof_quads[1] += qm; prof_quads[2] += qc;
    prof[0] += t1 - t0; prof[1] += t2 - t1; prof[2] += t2b - t2; prof[3] += t3 - t2b;
    glShadeModel(GL_FLAT);
    glAlphaFunc(GL_GREATER, 0.1f);
    double t4 = plat_time();
    render_entities(w, p, partial, &fr);
    render_tile_entities(w, p, partial, &fr);
    render_world_entities(w, p, partial, &fr);
    if (getenv("SC_PROFILE")) {
        glFinish();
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
    render_block_damage(g, partial);
    rw_setup_fog(w, p, 0, partial);
    particles_render(w, p, partial);
    render_weather(g, partial);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glAlphaFunc(GL_GREATER, 0.1f);
    glDepthMask(GL_FALSE);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glShadeModel(GL_SMOOTH);
    quads += chunks_draw_layer(LAYER_TRANSLUCENT, cx, cy, cz, &fr);
    glShadeModel(GL_FLAT);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_FOG);
    if (cy + e->eyeHeight >= 128.0) rw_render_clouds(w, p, partial);
    g->debug_fps_quads = quads;
    glClear(GL_DEPTH_BUFFER_BIT);
    render_hand(g, partial);
}

static void render_frame(Game *g, float partial) {
    glViewport(0, 0, g->display_width, g->display_height);
    if (g->world && g->player) {
        if (g->in_game_has_focus && !g->screen) {
            int dx, dy;
            plat_mouse_delta(&dx, &dy);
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
        }
        update_mouse_over(g, partial);
        render_world(g, partial);
        gui_begin_2d(g);
        dimension_render_overlay(g, partial);
        hud_draw(g, partial);
        net_scoreboard_draw(g);
        if (key_is_down(&g_options, KB_PLAYERLIST)) net_tab_overlay_draw(g);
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
    }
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
    char dir[1200], path[1300], stamp[64];
    snprintf(dir, sizeof dir, "%s/screenshots", g->game_dir);
    dir_create(dir);
    time_t t = time(NULL);
    strftime(stamp, sizeof stamp, "%Y-%m-%d_%H.%M.%S", localtime(&t));
    snprintf(path, sizeof path, "%s/%s.png", dir, stamp);
    if (png_write(path, flip, w, h)) game_chat(g, "%s", i18n_fmt("screenshot.success", stamp));
    else game_chat(g, "%s", i18n_fmt("screenshot.failure", "write error"));
    free(px);
    free(flip);
}

/* ------------------------------------------------------------------ input scripts (automated testing)
 * Lines: "<frame> key <KEYCODE>" | "<frame> keyup <KEYCODE>" | "<frame> down <button>" | "<frame> up <button>" |
 *        "<frame> char <codepoint>" | "<frame> look <yaw> <pitch>" | "<frame> cmd /..." | "<frame> shot <file.png>" |
 *        "<frame> mouse <x> <y>" (window pixels) | "<frame> quit" */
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

static void take_screenshot_to(Game *g, const char *path) {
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

static void script_run(Game *g, int frame) {
    while (script_pos < script_count && script[script_pos].frame <= frame) {
        ScriptLine *l = &script[script_pos++];
        log_info("script frame %d: %s %s", frame, l->op, l->arg);
        Event ev;
        memset(&ev, 0, sizeof ev);
        int mx = script_mouse_x >= 0 ? script_mouse_x : g->display_width / 2;
        int my = script_mouse_y >= 0 ? script_mouse_y : g->display_height / 2;
        if (!strcmp(l->op, "key")) { ev.type = EV_KEY_DOWN; ev.key = atoi(l->arg); handle_event(g, &ev); }
        else if (!strcmp(l->op, "keyup")) { ev.type = EV_KEY_UP; ev.key = atoi(l->arg); handle_event(g, &ev); }
        else if (!strcmp(l->op, "char")) { ev.type = EV_CHAR; ev.chr = (uint32_t)atoi(l->arg); handle_event(g, &ev); }
        else if (!strcmp(l->op, "down")) { ev.type = EV_MOUSE_DOWN; ev.key = atoi(l->arg); ev.x = mx; ev.y = my; g->in_game_has_focus = 1; handle_event(g, &ev); }
        else if (!strcmp(l->op, "up")) { ev.type = EV_MOUSE_UP; ev.key = atoi(l->arg); ev.x = mx; ev.y = my; handle_event(g, &ev); }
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
    }
}

int game_script_mouse(int *x, int *y) {
    if (script_mouse_x < 0) return 0;
    *x = script_mouse_x; *y = script_mouse_y;
    return 1;
}

/* ------------------------------------------------------------------ main */
static void find_root(char *out, size_t n, const char *argv0) {
    const char *candidates[] = {".", "..", "../..", NULL};
    for (int i = 0; candidates[i]; i++) {
        char probe[1200];
        snprintf(probe, sizeof probe, "%s/libraries/com/mojang/minecraft/1.12.2/minecraft-1.12.2-client.jar", candidates[i]);
        if (file_exists(probe)) { snprintf(out, n, "%s", candidates[i]); return; }
    }
    /* relative to the executable */
    char exe[1024];
    snprintf(exe, sizeof exe, "%s", argv0);
    for (char *p = exe + strlen(exe); p > exe; p--) if (*p == '/' || *p == '\\') { *p = 0; break; }
    snprintf(out, n, "%s/..", exe);
}

#ifdef __OpenBSD__
#include <unistd.h>
#include <errno.h>
/* OpenBSD: optionally restrict the process once the window, assets and audio device are up.
 *   prot_exec  Mesa's llvmpipe JIT
 *   drm        direct rendering through /dev/dri
 *   sendfd     GLX/DRI3 and Present pass buffer descriptors to the X server; sndio passes one too
 *   recvfd     the X server hands descriptors back
 *   unix       the X11 and sndiod sockets;  audio  sndio's raw device;  inet dns  multiplayer
 * This is OFF by default: a promise this list misses kills the process outright (SIGABRT) rather than failing a
 * call, and the exact set depends on the GL driver in use. Set SC_PLEDGE=1 to turn it on. */
static void drop_privileges(void) {
    if (!getenv("SC_PLEDGE")) return;
    if (pledge("stdio rpath wpath cpath tmppath flock unix sendfd recvfd inet dns prot_exec drm audio", NULL) == -1)
        log_warn("pledge failed (%s); continuing unrestricted", strerror(errno));
}
#else
static void drop_privileges(void) {}
#endif

int main(int argc, char **argv) {
    Game *g = &g_game;
    memset(g, 0, sizeof *g);
    const char *world_arg = NULL, *root_arg = NULL, *shot_arg = NULL;
    const char *gamedir_arg = NULL, *new_world_arg = NULL, *new_seed_arg = NULL;
    const char *exec_args[16];
    int exec_count = 0;
    float look_yaw = 0, look_pitch = 0;
    int have_look = 0;
    int frames_arg = 0, width = 854, height = 480;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--world") && i + 1 < argc) world_arg = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root_arg = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames_arg = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) shot_arg = argv[++i];
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) width = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) height = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--exec") && i + 1 < argc && exec_count < 16) exec_args[exec_count++] = argv[++i];
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) script_load(argv[++i]);
        else if (!strcmp(argv[i], "--gamedir") && i + 1 < argc) gamedir_arg = argv[++i];
        else if (!strcmp(argv[i], "--new-world") && i + 2 < argc) { new_world_arg = argv[++i]; new_seed_arg = argv[++i]; }
        else if (!strcmp(argv[i], "--look") && i + 2 < argc) { look_yaw = (float)atof(argv[++i]); look_pitch = (float)atof(argv[++i]); have_look = 1; }
    }
    if (root_arg) snprintf(g->root, sizeof g->root, "%s", root_arg);
    else find_root(g->root, sizeof g->root, argv[0]);
    if (gamedir_arg) snprintf(g->game_dir, sizeof g->game_dir, "%s", gamedir_arg);
    else snprintf(g->game_dir, sizeof g->game_dir, "%s/1.12.2", g->root);
    char opt_path[1300];
    snprintf(opt_path, sizeof opt_path, "%s/options.txt", g->game_dir);
    options_load(&g_options, opt_path);
    log_info("SlopCraft starting, game directory %s", g->game_dir);

    blocks_init();
    item_init();
    if (!assets_init(g->root)) fatal("could not open the Minecraft 1.12.2 client jar under %s", g->root);
    if (!models_init()) fatal("model loading failed");
    item_models_init();
    if (!plat_init("Minecraft 1.12.2", width, height)) fatal("could not create a window");
    plat_set_vsync(g_options.vsync);
    plat_get_size(&g->display_width, &g->display_height);
    update_scaled(g);
    g->focused = 1;
    models_upload_atlas(g_options.mipmap_levels);
    rw_init();
    biome_colors_init();
    font_init(g_options.force_unicode_font);
    i18n_load(g_options.lang);
    commands_init();                  /* also registers the command block and sign click command hooks */
    sound_init(g->root);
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
    drop_privileges();

    if (new_world_arg) {
        if (!game_create_world(g, new_world_arg, new_world_arg, atoll(new_seed_arg), 0, "default")) log_warn("could not create world");
        world_arg = NULL;
        for (int i = 0; g->world && i < exec_count; i++) run_command_as_operator(g, exec_args[i]);
    }
    if (world_arg) {
        if (!game_load_world(g, world_arg)) log_warn("could not load world '%s'", world_arg);
        for (int i = 0; g->world && i < exec_count; i++) run_command_as_operator(g, exec_args[i]);
        if (g->player && have_look) {
            g->player->e.rotationYaw = g->player->e.prevRotationYaw = look_yaw;
            g->player->e.rotationPitch = g->player->e.prevRotationPitch = look_pitch;
        }
    }
    if (!g->world) game_display_screen(g, screen_main_menu());

    g->running = 1;
    double last = plat_time();
    g->fps_time = last;
    int frame = 0;
    while (g->running) {
        Event ev;
        while (plat_poll_event(&ev)) handle_event(g, &ev);
        double now = plat_time();
        g->tick_accum += (now - last) * 20.0;
        last = now;
        if (g->tick_accum > 10.0) g->tick_accum = 10.0;
        double t_ticks = plat_time();
        while (g->tick_accum >= 1.0) {
            run_tick(g);
            g->tick_accum -= 1.0;
        }
        g_prof_ticks += plat_time() - t_ticks;
        g->partial = g->is_game_paused ? 0.0f : (float)g->tick_accum;
        if (script_count) script_run(g, frame);
        g->frame_id++;
        double t_frame = plat_time();
        render_frame(g, g->partial);
        sound_update(g->player ? &g->player->e : NULL, g->partial);
        plat_swap_buffers();
        g_prof_frame += plat_time() - t_frame;
        frame++;
        g->frame_counter++;
        if (plat_time() - g->fps_time >= 1.0) {
            g->fps = g->frame_counter;
            g->frame_counter = 0;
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
            if (spent < target) plat_sleep_ms((int)((target - spent) * 1000.0));
        }
    }
    if (net_active()) net_disconnect(g, NULL);
    if (g->world) {
        save_player_into_level(g);
        if (g->player) player_remove_vehicle_on_logout(g->player);
        advancements_save(g);
        stats_save(g);
        chunks_shutdown();
        maps_free(g->world);
        world_close(g->world);
    }
    options_save(&g_options, opt_path);
    sound_shutdown();
    plat_shutdown();
    return 0;
}
