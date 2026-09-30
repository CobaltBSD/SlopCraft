/* server_progress.c - the server side of the four subsystems that used to belong to the local client alone:
 * statistics, advancements, the recipe book and the scoreboard.
 *
 *   statistics     StatisticsManagerServer.  Every served player has its own table (stats.h), loaded from and
 *                  saved to <world>/stats/<uuid>.json, and CPacketClientStatus REQUEST_STATS answers with
 *                  SPacketStatistics carrying the entries that changed since the last request (getDirty).
 *   advancements   PlayerAdvancements.  Progress per player (advancements.h) in <world>/advancements/<uuid>.json.
 *                  The join sequence sends one SPacketAdvancementInfo with firstSync set, carrying every visible
 *                  advancement's definition (Advancement.Builder.writeTo, DisplayInfo.writeTo) and its progress;
 *                  afterwards only the advancements whose progress moved are sent.  CPacketSeenAdvancements
 *                  OPENED_TAB is remembered and echoed back with SPacketSelectAdvancementsTab.
 *   recipe book    RecipeBookServer.  The unlocked set per player is in the same ServerProgress, saved inside the
 *                  player's own NBT ("recipeBook") like vanilla.  SPacketRecipeBook INIT goes out on join, ADD
 *                  whenever a recipe is unlocked, and CPacketRecipeInfo carries the two settings and markSeen.
 *                  CPacketPlaceRecipe fills the open crafting grid (ServerRecipePlacer) and answers with
 *                  SPacketPlaceGhostRecipe.
 *   scoreboard     ServerScoreboard.  scoreboard.c already raises the four broadcast points as an SbListener
 *                  (scoreboard.h); this file turns them into SPacketScoreboardObjective / SPacketUpdateScore /
 *                  SPacketDisplayObjective / SPacketTeams, and PlayerList.sendScoreboard sends the whole thing to
 *                  a joining player.
 *
 * Nothing here is reachable without a server: the per-player state is hung off ServerProgress (server.h), which
 * only exists for a player the server serves, and the modules above hand out the local client's copy for every
 * other Player.  That is what keeps all four off the client's thread once the server has one of its own. */
#include "server_internal.h"
#include "advancements.h"
#include "stats.h"
#include "scoreboard.h"
#include "maps.h"
#include "crafting.h"
#include "gui_container.h"
#include "world.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================== paths */
static int progress_path(ServerPlayer *sp, const char *sub, char *out, size_t n) {
    World *w = sp && sp->p ? sp->p->e.world : NULL;
    if (!w || !w->dir[0]) return 0;
    snprintf(out, n, "%s/%s/%s.json", w->dir, sub, sp->uuid_str);
    return 1;
}

static int progress_dir(ServerPlayer *sp, const char *sub) {
    World *w = sp && sp->p ? sp->p->e.world : NULL;
    if (!w || !w->dir[0] || w->read_only) return 0;
    char dir[1300];
    snprintf(dir, sizeof dir, "%s/%s", w->dir, sub);
    dir_create(dir);
    return 1;
}

/* PlayerList.readPlayerDataFromFile's companions: the statistics and advancement files of this uuid */
void sv_progress_load(ServerPlayer *sp) {
    char path[1300];
    if (progress_path(sp, "stats", path, sizeof path)) {
        int n = stats_player_load(sp->p, path);
        if (n > 0) sv_log("Loaded %d statistics of %s", n, sp->name);
    }
    if (progress_path(sp, "advancements", path, sizeof path)) adv_player_load(sp->p, path);
    /* the recipe book is part of the player's own NBT, read by sv_progress_read_nbt below */
    stats_player_mark_all_dirty(sp->p);
}

void sv_progress_save(ServerPlayer *sp) {
    char path[1300];
    World *w = sp && sp->p ? sp->p->e.world : NULL;
    if (!w || w->read_only) return;
    if (stats_player_dirty(sp->p) && progress_dir(sp, "stats") && progress_path(sp, "stats", path, sizeof path))
        stats_player_save(sp->p, path);
    if (adv_player_dirty(sp->p) && progress_dir(sp, "advancements") && progress_path(sp, "advancements", path, sizeof path))
        adv_player_save(sp->p, path);
}

/* the "recipeBook" compound of the player NBT (RecipeBookServer.write / read) */
void sv_progress_write_nbt(ServerPlayer *sp, Nbt *tag) {
    if (!sp || !sp->p || !tag) return;
    nbt_remove(tag, "recipeBook");
    nbt_add(tag, adv_player_recipe_book_write(sp->p, "recipeBook"));
}

void sv_progress_read_nbt(ServerPlayer *sp, const Nbt *tag) {
    if (!sp || !sp->p) return;
    adv_player_recipe_book_read(sp->p, tag ? nbt_get(tag, "recipeBook") : NULL);
}

/* ================================================================== SPacketStatistics */
typedef struct { Buf b; int n; } StatOut;

static void stat_collect(void *ctx, const char *name, int value) {
    StatOut *o = ctx;
    pw_string(&o->b, name);
    pw_varint(&o->b, value);
    o->n++;
}

/* StatisticsManagerServer.sendStats: the entries changed since the last request, and nothing at all when none
 * changed (vanilla still sends the empty packet, which is what closes GuiStats' "downloading" state). */
void sv_send_statistics(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    StatOut o;
    memset(&o, 0, sizeof o);
    stats_each_dirty(sp->p, stat_collect, &o, 1);
    Buf b = {0};
    pw_varint(&b, o.n);
    pw_bytes(&b, o.b.data, o.b.len);
    buf_free(&o.b);
    sv_pkt(sp, SP_STATISTICS, &b);
}

/* ================================================================== SPacketAdvancementInfo */
/* DisplayInfo.writeTo */
static void write_display(Buf *b, const Advancement *a) {
    char *title = json_to_text(a->title), *desc = json_to_text(a->description);
    pw_string(b, title ? title : "{\"text\":\"\"}");
    pw_string(b, desc ? desc : "{\"text\":\"\"}");
    free(title);
    free(desc);
    pw_slot(b, &a->icon);
    pw_varint(b, (int)a->frame);
    int flags = 0;
    if (a->background[0]) flags |= 1;
    if (a->show_toast) flags |= 2;
    if (a->hidden) flags |= 4;
    pw_i32(b, flags);
    if (a->background[0]) pw_string(b, a->background);
    pw_f32(b, a->x);
    pw_f32(b, a->y);
}

/* Advancement.Builder.writeTo */
static void write_advancement(Buf *b, const Advancement *a) {
    pw_string(b, a->id);
    pw_bool(b, a->parent != NULL);
    if (a->parent) pw_string(b, a->parent->id);
    pw_bool(b, a->has_display);
    if (a->has_display) write_display(b, a);
    pw_varint(b, a->criteria_count);
    for (int i = 0; i < a->criteria_count; i++) pw_string(b, a->criteria[i].name);
    pw_varint(b, a->requirement_count);
    for (int g = 0; g < a->requirement_count; g++) {
        pw_varint(b, a->requirement_len[g]);
        for (int k = 0; k < a->requirement_len[g]; k++) pw_string(b, a->criteria[a->requirements[g][k]].name);
    }
}

/* AdvancementProgress.write */
static void write_progress(Buf *b, ServerPlayer *sp, const Advancement *a) {
    pw_string(b, a->id);
    pw_varint(b, a->criteria_count);
    for (int i = 0; i < a->criteria_count; i++) {
        int64_t when = 0;
        int got = adv_player_obtained(sp->p, a, i, &when);
        pw_string(b, a->criteria[i].name);
        pw_bool(b, got);
        if (got) pw_i64(b, when * 1000);       /* PacketBuffer.writeDate: Date.getTime(), milliseconds */
    }
}

/* PlayerAdvancements.flushDirty.  first_sync sends every advancement's definition and the progress of the ones
 * that have any; afterwards only `only` (NULL = every advancement with progress) is sent as a progress update. */
static void send_advancement_info(ServerPlayer *sp, int first_sync, const Advancement *only) {
    if (!sp || !sp->p) return;
    Buf add = {0}, prog = {0};
    int n_add = 0, n_prog = 0;
    int count = adv_count();
    for (int i = 0; i < count; i++) {
        Advancement *a = adv_at(i);
        if (first_sync) {
            write_advancement(&add, a);
            n_add++;
        }
        if (only ? a == only : adv_player_has_progress(sp->p, a)) {
            write_progress(&prog, sp, a);
            n_prog++;
        }
    }
    Buf b = {0};
    pw_bool(&b, first_sync);
    pw_varint(&b, n_add);
    pw_bytes(&b, add.data, add.len);
    pw_varint(&b, 0);                          /* advancementsToRemove */
    pw_varint(&b, n_prog);
    pw_bytes(&b, prog.data, prog.len);
    buf_free(&add);
    buf_free(&prog);
    sv_pkt(sp, SP_ADVANCEMENT_INFO, &b);
}

void sv_send_advancements(ServerPlayer *sp, int reset) {
    send_advancement_info(sp, reset, NULL);
    if (reset) sp->adv_sent = 1;
    /* PlayerAdvancements.setSelectedTab: the tab the client last opened is echoed back on join */
    if (reset) sv_send_selected_tab(sp);
}

void sv_send_selected_tab(ServerPlayer *sp) {
    if (!sp) return;
    Buf b = {0};
    pw_bool(&b, sp->selected_tab[0] != 0);
    if (sp->selected_tab[0]) pw_string(&b, sp->selected_tab);
    sv_pkt(sp, SP_SELECT_ADVANCEMENT_TAB, &b);
}

/* PlayerAdvancements.grantCriterion's "this one moved" update (server.h) */
int server_advancement_progress(Entity *player, const void *advancement) {
    ServerPlayer *sp = g_server.running ? sv_player_of(player) : NULL;
    if (!sp || !sp->c) return 0;
    if (sp->adv_sent) send_advancement_info(sp, 0, advancement);
    return 1;
}

/* PlayerList.sendMessage of the completion announcement */
int server_advancement_announce(Entity *player, const char *key, const char *title) {
    ServerPlayer *sp = g_server.running ? sv_player_of(player) : NULL;
    if (!sp || !sp->c) return 0;
    const char *args[2] = {sp->name, title};
    char *json = sv_translate_json(key, 2, args);
    for (int i = 0; i < g_server.player_count; i++) sv_send_chat_json(g_server.players[i], json, CHAT_CHAT);
    free(json);
    sv_log("%s has made the advancement %s", sp->name, title);
    return 1;
}

/* ================================================================== SPacketRecipeBook */
/* CraftingManager.REGISTRY id of a recipe name: 11 + the crafting recipe index (the first eleven are dynamic) */
static int recipe_registry_id(const char *name) {
    int total = crafting_recipe_count();
    for (int i = 0; i < total; i++) {
        const char *p = crafting_recipe_name(i);
        if (strchr(p, ':')) { if (!strcmp(p, name)) return 11 + i; continue; }   /* a mod's: "<mod>:<name>" */
        if (!strncmp(p, "recipes/", 8)) p += 8;
        char nm[160];
        snprintf(nm, sizeof nm, "minecraft:%s", p);
        char *dot = strrchr(nm, '.');
        if (dot && !strcmp(dot, ".json")) *dot = 0;
        if (!strcmp(nm, name)) return 11 + i;
    }
    return -1;
}

static void recipe_name_of(int index, char *out, size_t n) {
    const char *p = crafting_recipe_name(index);
    if (strchr(p, ':')) { snprintf(out, n, "%s", p); return; }   /* a mod's recipe: already "<mod>:<name>" */
    if (!strncmp(p, "recipes/", 8)) p += 8;
    snprintf(out, n, "minecraft:%s", p);
    char *dot = strrchr(out, '.');
    if (dot && !strcmp(dot, ".json")) *dot = 0;
}

/* state 0 INIT (everything unlocked, plus the ones still to be displayed), 1 ADD, 2 REMOVE */
static void send_recipe_book(ServerPlayer *sp, int state, const char *const *names, int count) {
    if (!sp || !sp->p) return;
    Buf ids = {0}, shown = {0};
    int n = 0, m = 0;
    for (int i = 0; i < count; i++) {
        int id = recipe_registry_id(names[i]);
        if (id < 0) continue;
        pw_varint(&ids, id);
        n++;
        if (state == 0 && adv_player_recipe_is_new(sp->p, names[i])) { pw_varint(&shown, id); m++; }
    }
    Buf b = {0};
    pw_varint(&b, state);
    pw_bool(&b, adv_player_recipe_book_gui_open(sp->p));
    pw_bool(&b, adv_player_recipe_book_filtering(sp->p));
    pw_varint(&b, n);
    pw_bytes(&b, ids.data, ids.len);
    if (state == 0) {
        pw_varint(&b, m);
        pw_bytes(&b, shown.data, shown.len);
    }
    buf_free(&ids);
    buf_free(&shown);
    sv_pkt(sp, SP_RECIPE_BOOK, &b);
}

void sv_send_recipe_book(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    int total = crafting_recipe_count();
    const char **names = xmalloc(sizeof(char *) * (size_t)(total ? total : 1));
    char (*buf)[160] = xmalloc(sizeof(char[160]) * (size_t)(total ? total : 1));
    int n = 0;
    for (int i = 0; i < total; i++) {
        recipe_name_of(i, buf[n], sizeof buf[n]);
        if (!adv_player_recipe_unlocked(sp->p, buf[n])) continue;
        names[n] = buf[n];
        n++;
    }
    send_recipe_book(sp, 0, names, n);
    free(names);
    free(buf);
}

/* the recipes unlocked since the last tick, as one SPacketRecipeBook ADD (RecipeBookServer.sendPacket) */
void sv_progress_flush_recipes(ServerPlayer *sp) {
    if (!sp || !sp->p) return;
    char **names = NULL;
    int n = adv_player_take_new_recipes(sp->p, &names);
    if (n > 0) send_recipe_book(sp, 1, (const char *const *)names, n);
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
}

/* CPacketRecipeInfo: either the two book settings, or "this recipe has been shown now" */
void sv_recipe_info(ServerPlayer *sp, int shown, const char *recipe, int gui_open, int filtering) {
    if (!sp || !sp->p) return;
    if (shown) adv_player_recipe_mark_seen(sp->p, recipe);
    else adv_player_recipe_book_settings(sp->p, gui_open, filtering);
}

int sv_recipe_index_of_id(int registry_id) {
    int index = registry_id - 11;
    return index >= 0 && index < crafting_recipe_count() ? index : -1;
}

int sv_recipe_registry_id(int index) { return index >= 0 ? 11 + index : -1; }

void sv_recipe_info_by_id(ServerPlayer *sp, int registry_id) {
    int index = sv_recipe_index_of_id(registry_id);
    if (index < 0 || !sp || !sp->p) return;
    char nm[160];
    recipe_name_of(index, nm, sizeof nm);
    adv_player_recipe_mark_seen(sp->p, nm);
}

/* SPacketPlaceGhostRecipe: the recipe the client asked for could not be laid out */
void sv_send_place_ghost_recipe(ServerPlayer *sp, int window, int registry_id) {
    Buf b = {0};
    pw_u8(&b, window & 0xFF);
    pw_varint(&b, registry_id);
    sv_pkt(sp, SP_PLACE_GHOST_RECIPE, &b);
}

/* ================================================================== the scoreboard (ServerScoreboard)
 * scoreboard.c raises these four the moment the change happens, on whatever thread the server runs on. */
static void objective_packet(ServerPlayer *sp, const SbObjective *o, int mode) {
    Buf b = {0};
    pw_string(&b, o->name);
    pw_u8(&b, mode);
    if (mode == 0 || mode == 2) {
        pw_string(&b, o->display ? o->display : o->name);
        pw_string(&b, o->render == SB_HEARTS ? "hearts" : "integer");
    }
    sv_pkt(sp, SP_SCOREBOARD_OBJECTIVE, &b);
}

static void score_packet(ServerPlayer *sp, const char *entry, const SbObjective *o, const SbScore *sc) {
    Buf b = {0};
    pw_string(&b, entry);
    pw_varint(&b, sc ? 0 : 1);                 /* SPacketUpdateScore.Action CHANGE / REMOVE */
    pw_string(&b, o ? o->name : "");
    if (sc) pw_varint(&b, sc->value);
    sv_pkt(sp, SP_UPDATE_SCORE, &b);
}

static void display_packet(ServerPlayer *sp, int slot, const SbObjective *o) {
    Buf b = {0};
    pw_u8(&b, slot);
    pw_string(&b, o ? o->name : "");
    sv_pkt(sp, SP_DISPLAY_OBJECTIVE, &b);
}

/* SPacketTeams: mode 0 create, 1 remove, 2 update, 3 add players, 4 remove players */
static void team_packet(ServerPlayer *sp, const SbTeam *t, int mode, const char *entry) {
    Buf b = {0};
    pw_string(&b, t->name);
    pw_u8(&b, mode);
    if (mode == 0 || mode == 2) {
        pw_string(&b, t->display ? t->display : t->name);
        pw_string(&b, t->prefix ? t->prefix : "");
        pw_string(&b, t->suffix ? t->suffix : "");
        pw_u8(&b, (t->friendly_fire ? 1 : 0) | (t->see_invisibles ? 2 : 0));
        pw_string(&b, sb_visibility_name(t->nametag));
        pw_string(&b, sb_collision_name(t->collision));
        pw_u8(&b, t->color);
    }
    if (mode == 0 || mode == 3 || mode == 4) {
        if (entry) {
            pw_varint(&b, 1);
            pw_string(&b, entry);
        } else {
            const char *members[256];
            int n = sb_team_members(t, members, 256);
            pw_varint(&b, n);
            for (int i = 0; i < n; i++) pw_string(&b, members[i]);
        }
    }
    sv_pkt(sp, SP_TEAMS, &b);
}

static void on_objective(void *ctx, const SbObjective *o, int mode) {
    (void)ctx;
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i]->c) objective_packet(g_server.players[i], o, mode);
}

static void on_score(void *ctx, const char *entry, const SbObjective *o, const SbScore *sc) {
    (void)ctx;
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i]->c) score_packet(g_server.players[i], entry, o, sc);
}

static void on_display(void *ctx, int slot, const SbObjective *o) {
    (void)ctx;
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i]->c) display_packet(g_server.players[i], slot, o);
}

static void on_team(void *ctx, const SbTeam *t, int mode, const char *entry) {
    (void)ctx;
    for (int i = 0; i < g_server.player_count; i++)
        if (g_server.players[i]->c) team_packet(g_server.players[i], t, mode, entry);
}

static const SbListener SV_SB_LISTENER = {NULL, on_objective, on_score, on_display, on_team};

void sv_scoreboard_hooks_install(void) { sb_set_listener(&SV_SB_LISTENER); }
void sv_scoreboard_hooks_remove(void) { sb_set_listener(NULL); }

/* PlayerList.sendScoreboard: every team, then each shown objective with its slots and scores */
void sv_send_scoreboard(ServerPlayer *sp) {
    if (!sp || !sp->c) return;
    SbTeam *teams[64];
    int nt = sb_teams(teams, 64);
    for (int i = 0; i < nt; i++) team_packet(sp, teams[i], 0, NULL);
    for (int slot = 0; slot < SB_SLOTS; slot++) {
        SbObjective *o = sb_display_slot(slot);
        if (o) display_packet(sp, slot, o);
    }
    SbObjective *objs[64];
    int no = sb_objectives(objs, 64);
    for (int i = 0; i < no; i++) {
        if (!objs[i]->added) continue;
        objective_packet(sp, objs[i], 0);
        SbScore *scores[256];
        int ns = sb_sorted_scores(objs[i], scores, 256);
        for (int k = 0; k < ns; k++) {
            char entry[161];
            snprintf(entry, sizeof entry, "%s", scores[k]->entry ? scores[k]->entry : "");
            score_packet(sp, entry, objs[i], scores[k]);
        }
    }
}

/* ================================================================== SPacketMaps
 * EntityPlayerMP.onUpdate walks the inventory and sends one SPacketMaps per filled map the player carries, which
 * ItemMap.createMapDataPacket turns into the dirty rectangle of that player's own MapData.MapInfo (maps.h).
 * ItemMap.onUpdate itself - the exploration pass and the player markers - is maps_tick_player, which runs for any
 * Player and needs no server. */
static void send_map_packet(ServerPlayer *sp, MapData *d, int map_id) {
    int min_x = 0, min_z = 0, columns = 0, rows = 0;
    if (!maps_next_packet(sp->p, d, &min_x, &min_z, &columns, &rows)) return;
    Buf b = {0};
    pw_varint(&b, map_id);
    pw_u8(&b, d->scale);
    pw_bool(&b, d->tracking_position);
    pw_varint(&b, d->deco_count);
    for (int i = 0; i < d->deco_count; i++) {
        const MapDecoration *m = &d->decorations[i];
        pw_u8(&b, (m->type & 0xF) << 4 | (m->rotation & 0xF));
        pw_u8(&b, m->x);
        pw_u8(&b, m->y);
    }
    pw_u8(&b, columns);
    if (columns > 0) {
        pw_u8(&b, rows);
        pw_u8(&b, min_x);
        pw_u8(&b, min_z);
        uint8_t *pix = xmalloc((size_t)columns * (size_t)rows);
        for (int cx = 0; cx < columns; cx++)
            for (int cz = 0; cz < rows; cz++)
                pix[cx + cz * columns] = d->colors[min_x + cx + (min_z + cz) * 128];
        pw_bytearray(&b, pix, (size_t)columns * (size_t)rows);
        free(pix);
    }
    sv_pkt(sp, SP_MAP, &b);
}

static void send_maps_of(ServerPlayer *sp, ItemStack *st) {
    if (stack_empty(st) || st->id != ITEM_FILLED_MAP) return;
    MapData *d = maps_get(sp->p->e.world, st->damage);
    if (d) send_map_packet(sp, d, st->damage);
}

void sv_send_maps(ServerPlayer *sp) {
    Player *p = sp->p;
    World *w = p ? p->e.world : NULL;
    if (!w || w->is_remote) return;
    for (int i = 0; i < INV_MAIN; i++) send_maps_of(sp, &p->main[i]);
    for (int i = 0; i < INV_ARMOR; i++) send_maps_of(sp, &p->armor[i]);
    send_maps_of(sp, &p->offhand);
}

/* ================================================================== the per-player tick and the join sequence */
void sv_progress_tick(ServerPlayer *sp) {
    if (!sp || !sp->p || !sp->c) return;
    sb_player_tick(sp->p);            /* EntityPlayerMP.onUpdateEntity's scoreboard criteria (health .. level) */
    stats_tick_player(sp->p);
    advancements_tick_player(sp->p);
    sv_progress_flush_recipes(sp);
    maps_tick_player(sp->p);          /* ItemMap.onUpdate: the exploration pass and the player markers */
    sv_send_maps(sp);
}

void sv_progress_join(ServerPlayer *sp) {
    sv_send_advancements(sp, 1);
    sv_send_recipe_book(sp);
    sv_send_scoreboard(sp);
}
