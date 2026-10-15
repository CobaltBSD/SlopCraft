/* dimension.c - portal travel: Entity.setPortal and the portal counters (Entity.onEntityUpdate, EntityPlayerSP's
 * time-in-portal warp), PlayerList.transferEntityToWorld's coordinate scaling, Teleporter (placeInPortal /
 * placeInExistingPortal / makePortal) and, for single player in its default shape, switching the loaded World
 * between dimensions.
 *
 * Two callers now. The local player's travel is game_change_dimension below, which closes one World and opens
 * another because single player keeps one dimension loaded at a time. The integrated server's is
 * sv_change_dimension (server_players.c), which moves an EntityPlayerMP between two WorldServers that are both
 * open; it shares the geometry here through dimension_place_in_portal. The per-player state the Teleporter reads
 * back (lastPortalVec, teleportDirection) therefore lives on the Player (player.h) rather than in a static: a
 * remote player standing in a portal must not write over the host's.
 *
 * A client connected to a server - including the loopback one every single player session runs over - keeps only
 * the screen warp: the counter and the travel belong to Entity.onEntityUpdate, which vanilla guards with
 * "!world.isRemote", and the client waits for SPacketRespawn instead.
 *
 * Entity.changeDimension for mobs and items is the server's (server_players.c, sv_entity_change_dimension): the
 * Nether and the End are open on the server from the start, and an entity that walks into a portal is copied into
 * the other WorldServer, with dimension_place_in_existing_portal below putting it into a portal that is already
 * there. */
#include "game.h"
#include "gui.h"
#include "render.h"
#include "render_world.h"
#include "particles.h"
#include "blocks_internal.h"
#include "dragon_fight.h"
#include <stdlib.h>
#include <string.h>

int world_entity_count(World *w);
Entity *world_entity_at(World *w, int i);
Entity *world_add_entity(World *w, Entity *e);
void world_remove_entity_ptr(World *w, Entity *e);
void sound_play_ui(const char *name, float pitch);

/* PortalState (player.h) now lives on the Player, because the integrated server has one EntityPlayerMP per
 * connected player and each needs its own lastPortalVec: a remote player walking into a portal must not write over
 * the host's. ps_of returns the state of the player an Entity belongs to. */
static PortalState *ps_of(Entity *e) { return e && e->kind == ENT_PLAYER && e->player ? &e->player->portal : NULL; }

/* ------------------------------------------------------------------ portal geometry (BlockPortal.createPatternHelper) */
typedef struct { Facing forwards; int top_left_x, top_left_y, top_left_z; int width, height; } PortalPattern;

static int is_portal(World *w, int x, int y, int z) { return BS_ID(world_get_state(w, x, y, z)) == ID_PORTAL; }

static void portal_pattern(World *w, int x, int y, int z, PortalPattern *out) {
    BState s = world_get_state(w, x, y, z);
    /* PROP_HAXIS (x,z): axis X means the portal plane spans X */
    int axis_x = bs_get(s, &PROP_HAXIS) != 1;
    int dx = axis_x ? 1 : 0, dz = axis_x ? 0 : 1;
    int x0 = x, z0 = z, x1 = x, z1 = z, y0 = y, y1 = y;
    while (is_portal(w, x0 - dx, y, z0 - dz)) { x0 -= dx; z0 -= dz; }
    while (is_portal(w, x1 + dx, y, z1 + dz)) { x1 += dx; z1 += dz; }
    while (is_portal(w, x, y0 - 1, z)) y0--;
    while (is_portal(w, x, y1 + 1, z)) y1++;
    /* vanilla's pattern "forwards" for an X-axis portal is NORTH or SOUTH; use the positive rotation convention */
    out->forwards = axis_x ? FACE_NORTH : FACE_WEST;
    out->width = axis_x ? x1 - x0 + 1 : z1 - z0 + 1;
    out->height = y1 - y0 + 1;
    /* frontTopLeft: the top corner in the direction forwards.rotateY() is negative */
    out->top_left_y = y1;
    if (axis_x) { out->top_left_x = x1; out->top_left_z = z; }
    else { out->top_left_x = x; out->top_left_z = z0; }
}

static double pct(double v, double a, double b) { return (v - a) / (b - a); }

void dimension_entity_in_portal(Entity *e, int x, int y, int z) {
    PortalState *ps = ps_of(e);
    if (!ps) return;
    World *w = e->world;
    if (ps->time_until_portal > 0) { ps->time_until_portal = 10; return; }
    if (!ps->have_last || ps->last_x != x || ps->last_y != y || ps->last_z != z) {
        ps->last_x = x; ps->last_y = y; ps->last_z = z; ps->have_last = 1;
        PortalPattern pp;
        portal_pattern(w, x, y, z, &pp);
        int along_x = pp.forwards == FACE_NORTH;
        double corner = along_x ? pp.top_left_x : pp.top_left_z;
        double pos = along_x ? e->posX : e->posZ;
        ps->vec_x = fabs(pct(pos, corner + 1.0, corner + 1.0 - pp.width));
        ps->vec_y = pct(e->posY - 1.0, pp.top_left_y, pp.top_left_y - pp.height);
        ps->teleport_direction = pp.forwards;
    }
    ps->in_portal = 1;
}

/* ------------------------------------------------------------------ Teleporter */
static int teleporter_find_existing(World *w, Entity *e, float yaw) {
    const PortalState *ps = ps_of(e);
    double vec_x = ps ? ps->vec_x : 0.0, vec_y = ps ? ps->vec_y : 0.0;
    int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
    double best = -1.0;
    int bx = 0, by = 0, bz = 0;
    for (int i = -128; i <= 128; i++)
        for (int j = -128; j <= 128; j++) {
            int x = ex + i, z = ez + j;
            if (!world_is_chunk_loaded(w, x >> 4, z >> 4)) continue;
            int top = w->dimension == -1 ? 127 : 255;
            for (int y = top; y >= 0; y--) {
                if (!is_portal(w, x, y, z)) continue;
                while (is_portal(w, x, y - 1, z)) y--;
                double d = (double)(x - ex) * (x - ex) + (double)(y - ey) * (y - ey) + (double)(z - ez) * (z - ez);
                if (best < 0.0 || d < best) { best = d; bx = x; by = y; bz = z; }
            }
        }
    if (best < 0.0) return 0;
    PortalPattern pp;
    portal_pattern(w, bx, by, bz, &pp);
    int along_x = pp.forwards == FACE_NORTH;
    double px = bx + 0.5, pz = bz + 0.5;
    double corner = along_x ? pp.top_left_x : pp.top_left_z;
    double py = (double)(pp.top_left_y + 1) - vec_y * (double)pp.height;
    if (along_x) px = corner + 1.0 - vec_x * (double)pp.width;
    else pz = corner + 1.0 - vec_x * (double)pp.width;
    e->rotationYaw = yaw;
    entity_set_position(e, px, py, pz);
    e->motionX = e->motionY = e->motionZ = 0.0;
    return 1;
}

static void teleporter_make(World *w, Entity *e) {
    JRandom rnd;
    jr_seed(&rnd, w->info.seed);
    int ex = floor_i(e->posX), ey = floor_i(e->posY), ez = floor_i(e->posZ);
    int best_x = ex, best_y = ey, best_z = ez, best_dir = 0;
    double best = -1.0;
    int start = jr_next_int_n(&rnd, 4);
    int height = w->dimension == -1 ? 128 : 256;
    for (int pass = 0; pass < 2 && best < 0.0; pass++) {
        for (int x = ex - 16; x <= ex + 16; x++) {
            double dx = (double)x + 0.5 - e->posX;
            for (int z = ez - 16; z <= ez + 16; z++) {
                double dz = (double)z + 0.5 - e->posZ;
                for (int y = height - 1; y >= 0; y--) {
                    if (!world_is_air(w, x, y, z)) continue;
                    while (y > 0 && world_is_air(w, x, y - 1, z)) y--;
                    for (int dir = start; dir < start + (pass == 0 ? 4 : 2); dir++) {
                        int ox = dir % 2, oz = 1 - ox;
                        if (pass == 0 && dir % 4 >= 2) { ox = -ox; oz = -oz; }
                        int ok = 1;
                        for (int a = 0; a < (pass == 0 ? 3 : 1) && ok; a++)
                            for (int b = 0; b < 4 && ok; b++)
                                for (int c = -1; c < 4 && ok; c++) {
                                    int px = x + (b - 1) * ox + (pass == 0 ? a * oz : 0);
                                    int py = y + c;
                                    int pz = z + (b - 1) * oz - (pass == 0 ? a * ox : 0);
                                    if (c < 0 && !blk_material(world_get_state(w, px, py, pz))->solid) ok = 0;
                                    if (c >= 0 && !world_is_air(w, px, py, pz)) ok = 0;
                                }
                        if (!ok) continue;
                        double dy = (double)y + 0.5 - e->posY;
                        double d = dx * dx + dy * dy + dz * dz;
                        if (best < 0.0 || d < best) { best = d; best_x = x; best_y = y; best_z = z; best_dir = pass == 0 ? dir % 4 : dir % 2; }
                    }
                }
            }
        }
    }
    int ox = best_dir % 2, oz = 1 - ox;
    if (best_dir % 4 >= 2) { ox = -ox; oz = -oz; }
    BState obsidian = block_by_id(ID_OBSIDIAN)->default_state;
    if (best < 0.0) {
        best_y = clampi(best_y, 70, height - 10);
        for (int a = -1; a <= 1; a++)
            for (int b = 1; b < 3; b++)
                for (int c = -1; c < 3; c++)
                    world_set_state(w, best_x + (b - 1) * ox + a * oz, best_y + c, best_z + (b - 1) * oz - a * ox, c < 0 ? obsidian : BS_AIR, 3);
    }
    BState portal = bs_with(block_by_id(ID_PORTAL)->default_state, &PROP_HAXIS, ox == 0 ? 1 : 0);
    for (int pass = 0; pass < 4; pass++) {
        for (int b = 0; b < 4; b++)
            for (int c = -1; c < 4; c++) {
                int frame = b == 0 || b == 3 || c == -1 || c == 3;
                world_set_state(w, best_x + (b - 1) * ox, best_y + c, best_z + (b - 1) * oz, frame ? obsidian : portal, 2);
            }
    }
}

/* Teleporter.placeInExistingPortal alone: Entity.changeDimension for everything but a player only looks for a
 * portal (in the chunks that are loaded) and never builds one; 0 when there is none */
int dimension_place_in_existing_portal(World *w, Entity *e, float yaw) { return teleporter_find_existing(w, e, yaw); }

/* Teleporter.placeInPortal: also the integrated server's route for an EntityPlayerMP changing dimension
 * (server_players.c, PlayerList.transferEntityToWorld), which is why it is not static. */
void dimension_place_in_portal(World *w, Entity *e, float yaw) {
    if (w->dimension == 1) {
        int x = floor_i(e->posX), y = floor_i(e->posY) - 1, z = floor_i(e->posZ);
        BState obsidian = block_by_id(ID_OBSIDIAN)->default_state;
        for (int i = -2; i <= 2; i++)
            for (int j = -2; j <= 2; j++)
                for (int k = -1; k < 3; k++)
                    world_set_state(w, x + j, y + k, z - i, k < 0 ? obsidian : BS_AIR, 3);
        entity_set_position(e, x, y, z);
        e->rotationYaw = yaw;
        e->rotationPitch = 0.0f;
        e->motionX = e->motionY = e->motionZ = 0.0;
        return;
    }
    if (teleporter_find_existing(w, e, yaw)) return;
    teleporter_make(w, e);
    teleporter_find_existing(w, e, yaw);
}

/* ------------------------------------------------------------------ world switching */
static void move_player_to_world(Game *g, World *nw) {
    Player *p = g->player;
    World *ow = g->world;
    /* detach player from the old entity list (the End's exit portal may have done that already) */
    for (int i = 0; i < world_entity_count(ow); i++) {
        if (world_entity_at(ow, i) == &p->e) { world_entity_at(ow, i)->isDead = 0; break; }
    }
    world_remove_entity_ptr(ow, &p->e);
    world_add_entity(nw, &p->e);
    p->e.world = nw;
}

static int end_exit_queued;   /* EntityPlayerMP.queuedEndExit */
void game_change_dimension(Game *g, int dim);
static int g_respawning;   /* recreatePlayerEntity, not a portal transfer */
static void end_exit_after_credits(Game *g) {
    end_exit_queued = 0;
    if (g->world && g->world->dimension == 1) game_change_dimension(g, 1);
}

void game_change_dimension(Game *g, int dim) {
    Player *p = g->player;
    World *ow = g->world;
    if (!p || !ow) return;
    /* EntityPlayerMP.changeDimension: the End exit portal asks for dimension 1 again, which means "leave the End".
     * The first time, the end poem and credits (GuiWinGame) are shown and the player leaves when they finish; while
     * the exit is queued further portal contact is ignored.
     *
     * This is the old shape of single player, in which the local player lived in a World of its own. Every world is
     * served now: g->world is a WorldClient and the host is a loopback client, whose End exit is
     * sv_change_dimension_ex's (World.removeEntity, the credits, recreatePlayerEntity). In a world of its own the
     * player leaves the End's entity list while the credits run, as vanilla's does, so nothing there can see, target
     * or collide with it; move_player_to_world finds it already gone. It is not set dead: in this shape it is also
     * the client's own player. A WorldClient's list is left alone - it cannot be left (world_open fails below). */
    if (ow->dimension == 1 && dim == 1) {
        if (end_exit_queued) return;
        if (!p->seen_credits) {
            p->seen_credits = 1;
            end_exit_queued = 1;
            if (!ow->is_remote) world_remove_entity_ptr(ow, &p->e);
            game_display_screen(g, screen_win_game(1, end_exit_after_credits));
            return;
        }
        dim = 0;
    }
    if (dim == ow->dimension) return;
    int from = ow->dimension;
    float yaw = p->e.rotationYaw;
    double x = p->e.posX, y = p->e.posY, z = p->e.posZ;
    /* keep level-wide state in sync, then save the old dimension */
    Nbt *data = ow->info.raw ? nbt_get(ow->info.raw, "Data") : NULL;
    if (data) nbt_add(data, player_save(p, "Player"));
    dragon_fight_save(ow);          /* WorldProviderEnd.onWorldSave -> WorldInfo.setDimensionData */
    world_save_all(ow);
    dragon_fight_free(ow);
    World *nw = world_open(ow->dir, dim);
    if (!nw) { game_chat(g, "Could not open dimension %d", dim); return; }
    nw->session_lock_time = ow->session_lock_time;   /* one SaveHandler (and session.lock) for every dimension */
    nw->info.total_time = ow->info.total_time;
    nw->info.world_time = ow->info.world_time;
    nw->info.raining = ow->info.raining;
    nw->info.thundering = ow->info.thundering;
    nw->game = g;
    nw->on_block_change = ow->on_block_change;
    nw->on_light_change = ow->on_light_change;
    nw->listener_ctx = ow->listener_ctx;
    move_player_to_world(g, nw);
    /* the integrated server's players live in ow's entity list, which is about to go (server.h) */
    void server_world_closing(World *w);
    server_world_closing(ow);
    chunks_shutdown();
    particles_clear();
    void world_free_entities(World *w);
    world_free_entities(ow);
    world_close(ow);
    g->world = nw;
    /* PlayerList.transferEntityToWorld. A respawn is recreatePlayerEntity, not a portal transfer: no coordinate
     * scaling, no portal placement, and player_respawn does the bed / world-spawn placement afterwards. */
    if (!g_respawning && dim == -1) { x = clampd(x / 8.0, -29999872.0, 29999872.0); z = clampd(z / 8.0, -29999872.0, 29999872.0); }
    else if (!g_respawning && dim == 0 && from == -1) { x = clampd(x * 8.0, -29999872.0, 29999872.0); z = clampd(z * 8.0, -29999872.0, 29999872.0); }
    if (!g_respawning && dim == 1) { x = 100.0; y = 50.0; z = 0.0; }
    if (!g_respawning && from == 1 && dim == 0) {
        /* leaving the End: respawn at the bed or world spawn (credits screen omitted) */
        if (p->has_spawn) { x = p->spawn_x + 0.5; y = p->spawn_y + 0.1; z = p->spawn_z + 0.5; }
        else { x = nw->info.spawn_x + 0.5; z = nw->info.spawn_z + 0.5; world_get_chunk(nw, floor_i(x) >> 4, floor_i(z) >> 4); y = world_get_top_solid_or_liquid(nw, floor_i(x), floor_i(z)); }
    }
    x = clampd(x, -29999872.0 + 16, 29999872.0 - 16);
    entity_set_position(&p->e, x, y, z);
    world_request_chunks(nw, floor_i(x) >> 4, floor_i(z) >> 4, 3, 1000);
    if (!g_respawning && !(from == 1 && dim == 0)) dimension_place_in_portal(nw, &p->e, yaw);
    p->e.prevPosX = p->e.lastTickPosX = p->e.posX;
    p->e.prevPosY = p->e.lastTickPosY = p->e.posY;
    p->e.prevPosZ = p->e.lastTickPosZ = p->e.posZ;
    RenderSettings rs = {g_options.render_distance, g_options.ao, g_options.fancy_graphics, g_options.mipmap_levels, 1};
    chunks_init(nw, &rs);
    rw_set_nether_brightness(dim);
    p->portal.have_last = 0;
    log_info("changed dimension %d -> %d at %.1f %.1f %.1f", from, dim, p->e.posX, p->e.posY, p->e.posZ);
}

/* NetHandlerPlayServer.processClientStatus(PERFORM_RESPAWN) -> PlayerList.recreatePlayerEntity(player, 0, ...):
 * a dead player is always recreated in dimension 0, and the bed spawn is validated against that world. Without the
 * world switch player_respawn ran against the dimension the player died in and put them back in the Nether or the
 * End at the overworld's spawn coordinates. */
void game_respawn_player(Game *g) {
    if (!g || !g->player) return;
    if (g->world && g->world->dimension != 0) {
        g_respawning = 1;
        game_change_dimension(g, 0);
        g_respawning = 0;
    }
    player_respawn(g->player);
}

/* called once per client tick after player_tick */
void dimension_tick(Game *g) {
    Player *p = g->player;
    if (!p) return;
    PortalState *ps = &p->portal;
    /* EntityPlayerSP.onLivingUpdate keeps only timeInPortal - the screen warp. portalCounter and the travel itself
     * belong to Entity.onEntityUpdate, which is guarded by "!world.isRemote && world instanceof WorldServer": a
     * client connected to a server (or to the integrated one, over the loopback) waits for SPacketRespawn. */
    int remote = g->world && g->world->is_remote;
    p->prev_time_in_portal = p->time_in_portal;
    if (ps->in_portal) {
        if (p->time_in_portal == 0.0f) sound_play_ui("block.portal.trigger", jr_next_float(&g->world->rand) * 0.4f + 0.8f);
        p->time_in_portal += 0.0125f;
        if (p->time_in_portal >= 1.0f) p->time_in_portal = 1.0f;
        int max_time = p->disable_damage ? 1 : 80;
        if (!remote && ps->portal_counter++ >= max_time) {
            ps->portal_counter = max_time;
            ps->time_until_portal = 10;
            ps->in_portal = 0;
            game_change_dimension(g, g->world->dimension == -1 ? 0 : -1);
            return;
        }
        ps->in_portal = 0;
    } else if (entity_potion_duration(&p->e, EFF_NAUSEA) > 60) {
        /* EntityPlayerSP.onLivingUpdate: Nausea drives the same warp, more slowly, while over 3 seconds remain */
        p->time_in_portal += 0.006666667f;
        if (p->time_in_portal > 1.0f) p->time_in_portal = 1.0f;
    } else {
        if (p->time_in_portal > 0.0f) p->time_in_portal -= 0.05f;
        if (p->time_in_portal < 0.0f) p->time_in_portal = 0.0f;
        if (ps->portal_counter > 0) ps->portal_counter -= 4;
        if (ps->portal_counter < 0) ps->portal_counter = 0;
    }
    if (ps->time_until_portal > 0) ps->time_until_portal--;
}

/* GuiIngame.renderPortal overlay */
void dimension_render_overlay(Game *g, float partial) {
    Player *p = g->player;
    if (!p) return;
    float t = p->prev_time_in_portal + (p->time_in_portal - p->prev_time_in_portal) * partial;
    if (t <= 0.0f) return;
    if (t < 1.0f) { t *= t; t *= t; t = t * 0.8f + 0.2f; }
    int si = models_find_sprite("blocks/portal");
    if (si < 0) return;
    const Sprite *s = models_sprite(si);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1.0f, 1.0f, 1.0f, t);
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glBegin(GL_QUADS);
    glTexCoord2f(s->u0, s->v1); glVertex2f(0, (float)g->scaled_height);
    glTexCoord2f(s->u1, s->v1); glVertex2f((float)g->scaled_width, (float)g->scaled_height);
    glTexCoord2f(s->u1, s->v0); glVertex2f((float)g->scaled_width, 0);
    glTexCoord2f(s->u0, s->v0); glVertex2f(0, 0);
    glEnd();
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
}
