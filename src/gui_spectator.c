/* gui_spectator.c - GuiSpectator and the spectator menu (net.minecraft.client.gui.spectator: SpectatorMenu,
 * BaseSpectatorGroup, PlayerMenuObject, SpectatorDetails, categories.TeleportToPlayer / TeleportToTeam).
 *
 * The hotbar-style menu a spectator opens with a number key or the middle mouse button. The root page holds
 * "Teleport to Player" and "Teleport to Team"; slot 7 is the next-page arrow, slot 8 closes, slot 0 becomes the
 * previous-page arrow from page 2 on. Selecting a slot highlights it, selecting the highlighted slot again activates
 * it. The menu fades out 5 s after the last selection (alpha over the last 2 s) and then closes.
 *
 * The player list is the tab list (NetHandlerPlayClient.getPlayerInfoMap) without spectators, sorted by UUID; in
 * single player that list only holds the local player, who is a spectator, so the category is empty and drawn
 * disabled exactly like vanilla. Teams come from the scoreboard (net.h; single player has none). Picking a player
 * sends CPacketSpectate. Input reaches this file through the game.c hooks listed in gui.h. */
#include "gui.h"
#include "net.h"
#include "textures.h"
#include <stdlib.h>
#include <string.h>

#define SPEC_WIDGETS "textures/gui/spectator_widgets.png"
#define SPEC_MAX_ENTRIES 256

/* ISpectatorMenuObject kinds */
enum { SO_EMPTY, SO_CLOSE, SO_PREV, SO_NEXT_ON, SO_NEXT_OFF, SO_CAT_PLAYERS, SO_CAT_TEAMS, SO_PLAYER, SO_TEAM };
/* ISpectatorMenuView kinds */
enum { VIEW_ROOT, VIEW_PLAYERS, VIEW_TEAMS };

typedef struct { int kind, index; } SpecObj;

typedef struct {
    char name[17];
    uint8_t uuid[16];
} SpecPlayer;

typedef struct {
    char display[128], prefix[64];
    SpecPlayer members[NET_MAX_TEAM_MEMBERS];
    int member_count;
    int skin_member;                     /* random member whose skin is shown, -1 = legacy default skin */
} SpecTeam;

static struct {
    int active;                  /* GuiSpectator.menu != null */
    double last_selection_ms;    /* GuiSpectator.lastSelectionTime */
    int selected, page;
    int view;
    /* the lists are snapshots taken when the categories are created (BaseSpectatorGroup's constructor) */
    SpecPlayer players[SPEC_MAX_ENTRIES];       /* TeleportToPlayer of the root group */
    int player_count;
    SpecTeam teams[NET_MAX_TEAMS];              /* TeleportToTeam */
    int team_count;
    SpecPlayer view_players[SPEC_MAX_ENTRIES];  /* the TeleportToPlayer currently shown (root one or a team's) */
    int view_player_count;
} S;

static double now_ms(void) { return plat_time() * 1000.0; }

/* UUID.compareTo: most significant long, then least significant long, both signed */
static int64_t uuid_long(const uint8_t *b) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | b[i];
    return (int64_t)v;
}
static int uuid_cmp(const void *pa, const void *pb) {
    const SpecPlayer *a = pa, *b = pb;
    int64_t am = uuid_long(a->uuid), bm = uuid_long(b->uuid);
    if (am != bm) return am < bm ? -1 : 1;
    int64_t al = uuid_long(a->uuid + 8), bl = uuid_long(b->uuid + 8);
    return al < bl ? -1 : al > bl ? 1 : 0;
}

/* DefaultPlayerSkin.getDefaultSkin(uuid): (uuid.hashCode() & 1) == 1 -> alex */
static const char *default_skin(const uint8_t *uuid) {
    int64_t hilo = uuid_long(uuid) ^ uuid_long(uuid + 8);
    int h = (int)(int32_t)(hilo >> 32) ^ (int)(int32_t)hilo;
    return (h & 1) ? "textures/entity/alex.png" : "textures/entity/steve.png";
}

static const NetPlayerInfo *player_info_by_name(const char *name) {
    for (int i = 0; i < g_net.player_count; i++)
        if (!strcmp(g_net.players[i].name, name)) return &g_net.players[i];
    return NULL;
}

/* TeleportToPlayer(Collection<NetworkPlayerInfo>): non-spectators, PROFILE_ORDER (by UUID) */
static int collect_players(SpecPlayer *out, int max) {
    int n = 0;
    if (net_active()) {
        for (int i = 0; i < g_net.player_count && n < max; i++) {
            const NetPlayerInfo *pi = &g_net.players[i];
            if (pi->game_mode == 3) continue;
            snprintf(out[n].name, sizeof out[n].name, "%s", pi->name);
            memcpy(out[n].uuid, pi->uuid, 16);
            n++;
        }
    } else if (g_game.player && g_game.player->game_type != 3 && n < max) {
        /* the integrated server's tab list holds only the local player */
        const Entity *e = &g_game.player->e;
        snprintf(out[n].name, sizeof out[n].name, "%s", g_net.username[0] ? g_net.username : "Player");
        for (int k = 0; k < 8; k++) {
            out[n].uuid[k] = (uint8_t)((uint64_t)e->uuid_most >> (56 - 8 * k));
            out[n].uuid[8 + k] = (uint8_t)((uint64_t)e->uuid_least >> (56 - 8 * k));
        }
        n++;
    }
    qsort(out, (size_t)n, sizeof *out, uuid_cmp);
    return n;
}

/* TeleportToTeam: one TeamSelectionObject per scoreboard team, members that have a tab list entry */
static void collect_teams(void) {
    S.team_count = 0;
    if (!net_active()) return;   /* the single player scoreboard has no teams (no client scoreboard model) */
    for (int t = 0; t < NET_MAX_TEAMS; t++) {
        const NetTeam *nt = &g_net.teams[t];
        if (!nt->used) continue;
        SpecTeam *st = &S.teams[S.team_count++];
        memset(st, 0, sizeof *st);
        snprintf(st->display, sizeof st->display, "%s", nt->display);
        snprintf(st->prefix, sizeof st->prefix, "%s", nt->prefix);
        for (int m = 0; m < nt->member_count && st->member_count < NET_MAX_TEAM_MEMBERS; m++) {
            const NetPlayerInfo *pi = player_info_by_name(nt->members[m]);
            if (!pi) continue;
            SpecPlayer *sp = &st->members[st->member_count++];
            snprintf(sp->name, sizeof sp->name, "%s", pi->name);
            memcpy(sp->uuid, pi->uuid, 16);
        }
        st->skin_member = st->member_count ? rand() % st->member_count : -1;   /* new Random().nextInt(size) */
    }
}

/* ---------------------------------------------------------------- the current view's items */
static int view_size(void) {
    switch (S.view) {
    case VIEW_ROOT: return 2;
    case VIEW_PLAYERS: return S.view_player_count;
    case VIEW_TEAMS: return S.team_count;
    default: return 0;
    }
}

static SpecObj view_item(int i) {
    SpecObj o = {SO_EMPTY, 0};
    if (S.view == VIEW_ROOT) o.kind = i == 0 ? SO_CAT_PLAYERS : SO_CAT_TEAMS;
    else if (S.view == VIEW_PLAYERS) { o.kind = SO_PLAYER; o.index = i; }
    else if (S.view == VIEW_TEAMS) { o.kind = SO_TEAM; o.index = i; }
    return o;
}

/* SpectatorMenu.getItem */
static SpecObj menu_item(int n) {
    SpecObj o = {SO_EMPTY, 0};
    int k = n + S.page * 6;
    if (S.page > 0 && n == 0) { o.kind = SO_PREV; return o; }
    if (n == 7) { o.kind = k < view_size() ? SO_NEXT_ON : SO_NEXT_OFF; return o; }
    if (n == 8) { o.kind = SO_CLOSE; return o; }
    if (k < 0 || k >= view_size()) return o;
    return view_item(k);
}

static int team_enabled(int t) { return S.teams[t].member_count > 0; }

/* ISpectatorMenuObject.isEnabled */
static int obj_enabled(SpecObj o) {
    switch (o.kind) {
    case SO_CLOSE: case SO_PREV: case SO_NEXT_ON: case SO_PLAYER: return 1;
    case SO_CAT_PLAYERS: return S.player_count > 0;
    case SO_CAT_TEAMS:
        for (int t = 0; t < S.team_count; t++) if (team_enabled(t)) return 1;
        return 0;
    case SO_TEAM: return team_enabled(o.index);
    default: return 0;
    }
}

/* ISpectatorMenuObject.getSpectatorName (formatted) */
static const char *obj_name(SpecObj o) {
    switch (o.kind) {
    case SO_CLOSE: return i18n("spectatorMenu.close");
    case SO_PREV: return i18n("spectatorMenu.previous_page");
    case SO_NEXT_ON: case SO_NEXT_OFF: return i18n("spectatorMenu.next_page");
    case SO_CAT_PLAYERS: return i18n("spectatorMenu.teleport");
    case SO_CAT_TEAMS: return i18n("spectatorMenu.team_teleport");
    case SO_PLAYER: return S.view_players[o.index].name;
    case SO_TEAM: return S.teams[o.index].display;
    default: return "";
    }
}

/* ISpectatorMenuView.getPrompt */
static const char *view_prompt(void) {
    switch (S.view) {
    case VIEW_PLAYERS: return i18n("spectatorMenu.teleport.prompt");
    case VIEW_TEAMS: return i18n("spectatorMenu.team_teleport.prompt");
    default: return i18n("spectatorMenu.root.prompt");
    }
}

/* ---------------------------------------------------------------- SpectatorMenu */
static void menu_open(void) {
    double t = S.last_selection_ms;
    memset(&S, 0, sizeof S);
    S.last_selection_ms = t;
    S.active = 1;
    S.selected = -1;
    S.page = 0;
    S.view = VIEW_ROOT;
    S.player_count = collect_players(S.players, SPEC_MAX_ENTRIES);
    collect_teams();
}

static void menu_exit(void) {          /* SpectatorMenu.exit -> GuiSpectator.onSpectatorMenuClosed */
    S.active = 0;
    S.last_selection_ms = 0.0;
}

static void select_category(int view) {   /* SpectatorMenu.selectCategory */
    S.view = view;
    S.selected = -1;
    S.page = 0;
}

/* ISpectatorMenuObject.selectItem */
static void obj_select(SpecObj o) {
    switch (o.kind) {
    case SO_CLOSE: menu_exit(); break;
    case SO_PREV: S.page--; break;
    case SO_NEXT_ON: case SO_NEXT_OFF: S.page++; break;
    case SO_CAT_PLAYERS:
        memcpy(S.view_players, S.players, sizeof(SpecPlayer) * (size_t)S.player_count);
        S.view_player_count = S.player_count;
        select_category(VIEW_PLAYERS);
        break;
    case SO_CAT_TEAMS: select_category(VIEW_TEAMS); break;
    case SO_TEAM: {
        /* TeamSelectionObject.selectItem: new TeleportToPlayer(players) */
        const SpecTeam *t = &S.teams[o.index];
        S.view_player_count = 0;
        for (int i = 0; i < t->member_count; i++) S.view_players[S.view_player_count++] = t->members[i];
        qsort(S.view_players, (size_t)S.view_player_count, sizeof(SpecPlayer), uuid_cmp);
        select_category(VIEW_PLAYERS);
        break;
    }
    case SO_PLAYER:
        /* PlayerMenuObject.selectItem: CPacketSpectate(uuid). The integrated server teleports the spectator to that
         * player; the only single player entry would be the local player, who is never listed (spectator). */
        if (net_active()) net_send_spectate(S.view_players[o.index].uuid);
        break;
    default: break;
    }
}

static void menu_select_slot(int n) {   /* SpectatorMenu.selectSlot */
    SpecObj o = menu_item(n);
    if (o.kind == SO_EMPTY) return;
    if (S.selected == n && obj_enabled(o)) obj_select(o);
    else S.selected = n;
}

/* ---------------------------------------------------------------- GuiSpectator */
void gui_spectator_hotbar_selected(int slot) {
    S.last_selection_ms = now_ms();
    if (S.active) menu_select_slot(slot);
    else menu_open();
}

int gui_spectator_menu_active(void) { return S.active; }

void gui_spectator_scroll(int dir) {
    if (!S.active || dir == 0) return;
    int n = S.selected + dir;
    while (!(n < 0 || n > 8 || (menu_item(n).kind != SO_EMPTY && obj_enabled(menu_item(n))))) n += dir;
    if (n >= 0 && n <= 8) {
        menu_select_slot(n);
        S.last_selection_ms = now_ms();
    }
}

void gui_spectator_middle_click(void) {
    S.last_selection_ms = now_ms();
    if (S.active) {
        if (S.selected != -1) menu_select_slot(S.selected);
    } else {
        menu_open();
    }
}

static float hotbar_alpha(void) {      /* getHotbarAlpha */
    double l = S.last_selection_ms - now_ms() + 5000.0;
    return clampf((float)(l / 2000.0), 0.0f, 1.0f);
}

/* ISpectatorMenuObject.renderIcon at the current origin; b = brightness (1 or 0.25), a = alpha 0..255 */
static void obj_icon(SpecObj o, float b, int a) {
    float af = (float)a / 255.0f;
    switch (o.kind) {
    case SO_CLOSE: case SO_PREV: case SO_NEXT_ON: case SO_NEXT_OFF: case SO_CAT_PLAYERS: case SO_CAT_TEAMS: {
        int u = o.kind == SO_CLOSE ? 128 : o.kind == SO_PREV ? 144 : o.kind == SO_CAT_PLAYERS ? 0 : o.kind == SO_CAT_TEAMS ? 16 : 160;
        tex_bind(SPEC_WIDGETS);
        gui_draw_tex_scaled(0, 0, (float)u, 0.0f, 16, 16, 16, 16, 256.0f, 256.0f);
        break;
    }
    case SO_PLAYER:
        tex_bind(default_skin(S.view_players[o.index].uuid));
        glColor4f(1.0f, 1.0f, 1.0f, af);   /* PlayerMenuObject ignores the brightness */
        gui_draw_tex_scaled(2, 2, 8.0f, 8.0f, 12, 12, 8, 8, 64.0f, 64.0f);
        gui_draw_tex_scaled(2, 2, 40.0f, 8.0f, 12, 12, 8, 8, 64.0f, 64.0f);
        break;
    case SO_TEAM: {
        const SpecTeam *t = &S.teams[o.index];
        /* FontRenderer.getFormatFromString(prefix): a colour code restarts the format string, k-o / r append to it;
         * getColorCode(format.charAt(1)) only knows the lower case hex digits */
        char first = 0;
        for (const char *p = t->prefix; *p; p++) {
            if ((unsigned char)p[0] != 0xC2 || (unsigned char)p[1] != 0xA7 || !p[2]) continue;
            char c = p[2];
            char lc = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
            if ((lc >= '0' && lc <= '9') || (lc >= 'a' && lc <= 'f')) first = c;
            else if ((lc >= 'k' && lc <= 'o') || lc == 'r') { if (!first) first = c; }
            p += 2;
        }
        int color = first >= '0' && first <= '9' ? first - '0' : first >= 'a' && first <= 'f' ? first - 'a' + 10 : -1;
        if (color >= 0) {
            static const int RGB[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                        0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};
            int c = RGB[color];
            int r = (int)((float)(c >> 16 & 255) / 255.0f * b * 255.0f), g = (int)((float)(c >> 8 & 255) / 255.0f * b * 255.0f),
                bl = (int)((float)(c & 255) / 255.0f * b * 255.0f);
            gui_draw_rect(1, 1, 15, 15, (uint32_t)(r << 16 | g << 8 | bl) | (uint32_t)a << 24);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        tex_bind(t->skin_member >= 0 ? default_skin(t->members[t->skin_member].uuid) : "textures/entity/steve.png");
        glColor4f(b, b, b, af);
        gui_draw_tex_scaled(2, 2, 8.0f, 8.0f, 12, 12, 8, 8, 64.0f, 64.0f);
        gui_draw_tex_scaled(2, 2, 40.0f, 8.0f, 12, 12, 8, 8, 64.0f, 64.0f);
        break;
    }
    default: break;
    }
}

/* GuiSpectator.renderTooltip + renderPage + renderSlot: drawn by the HUD in place of the hotbar */
void gui_spectator_draw_hotbar(Game *g, float partial) {
    (void)partial;
    if (!S.active) return;
    float a = hotbar_alpha();
    if (a <= 0.0f) { menu_exit(); return; }
    int cx = g->scaled_width / 2;
    float y = (float)g->scaled_height - 22.0f * a;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1.0f, 1.0f, 1.0f, a);
    tex_bind("textures/gui/widgets.png");
    glPushMatrix();
    glTranslatef(0.0f, y, 0.0f);
    gui_draw_tex(cx - 91, 0, 0, 0, 182, 22);
    if (S.selected >= 0) gui_draw_tex(cx - 91 - 1 + S.selected * 20, -1, 0, 22, 24, 22);
    glPopMatrix();
    int ia = (int)(a * 255.0f);
    for (int i = 0; i < 9; i++) {
        SpecObj o = menu_item(i);
        if (o.kind == SO_EMPTY) continue;
        int x = g->scaled_width / 2 - 90 + i * 20 + 2;
        float sy = y + 3.0f;
        float b = obj_enabled(o) ? 1.0f : 0.25f;
        glPushMatrix();
        glTranslatef((float)x, sy, 0.0f);
        glColor4f(b, b, b, a);
        obj_icon(o, b, ia);
        glPopMatrix();
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (ia > 3 && obj_enabled(o)) {
            const char *key = key_display_name(g_options.keys[KB_HOTBAR_1 + i].code);
            glPushMatrix();
            glTranslatef(0.0f, sy - (float)(int)sy, 0.0f);
            font_draw_shadow(key, (float)(x + 19 - 2 - font_width(key)), (float)((int)sy + 6 + 3), 0xFFFFFFu + ((uint32_t)ia << 24));
            glPopMatrix();
        }
    }
    glColor4f(1, 1, 1, 1);
    glDisable(GL_BLEND);
}

/* GuiSpectator.renderSelectedItem: the highlighted slot's name, or the page prompt, above the menu */
void gui_spectator_draw_selected(Game *g) {
    int a = (int)(hotbar_alpha() * 255.0f);
    if (a <= 3 || !S.active) return;
    SpecObj o = menu_item(S.selected);
    const char *text = o.kind == SO_EMPTY ? view_prompt() : obj_name(o);
    if (!text) return;
    int x = (g->scaled_width - font_width(text)) / 2, y = g->scaled_height - 35;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    font_draw_shadow(text, (float)x, (float)y, 0xFFFFFFu + ((uint32_t)a << 24));
    glDisable(GL_BLEND);
}

/* ---------------------------------------------------------------- test access */
int gui_spectator_selected_slot(void) { return S.active ? S.selected : -1; }
int gui_spectator_page(void) { return S.page; }
const char *gui_spectator_slot_name(int slot) {
    SpecObj o = menu_item(slot);
    return o.kind == SO_EMPTY ? "" : obj_name(o);
}
int gui_spectator_slot_enabled(int slot) { return obj_enabled(menu_item(slot)); }
