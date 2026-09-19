/* net_gui.c - the multiplayer client GUI that is driven by the server instead of by local world state:
 *
 *   server containers   SPacketOpenWindow -> a GuiContainer whose container slots point into g_net.window_items
 *                       (net_client.c keeps them in sync from SPacketWindowItems / SPacketSetSlot) and whose
 *                       player-inventory slots point into the local InventoryPlayer, exactly like vanilla's
 *                       ContainerChest / ContainerFurnace / ... All clicks go out as CPacketClickWindow with a
 *                       fresh action number, the progress bars read SPacketWindowProperty (g_net.window_props),
 *                       and closing sends CPacketCloseWindow for the real window id.
 *                       GuiMerchant is driven by the MC|TrList payload and selects trades with MC|TrSel.
 *   tab list            GuiPlayerTabOverlay: SPacketPlayerListItem entries with ping bars, game mode and the
 *                       SPacketPlayerListHeaderFooter header / footer, drawn while the player-list key is held.
 *   scoreboard          GuiIngame.renderScoreboard sidebar plus the queries render_mobs.c uses for name tags
 *                       (team prefixes / suffixes and the below-name display slot).
 *   chat components     click (run_command / suggest_command; open_url is ignored) and hover (show_text) events of
 *                       the received chat lines, and CPacketTabComplete driven completion for the chat input.
 *
 * Nothing here is reachable in single player: every entry point returns early unless net_in_play(). */
#include "net.h"
#include "gui.h"
#include "gui_container.h"
#include "gui_screens.h"
#include "textures.h"
#include "options.h"
#include "platform.h"
#include "audio.h"          /* sound_stop (MC|StopSound) */
#include "events.h"         /* SoundCategory */
#include "maps.h"           /* book_open (MC|BOpen) */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define SECT "\xC2\xA7"
#define ICONS "textures/gui/icons.png"

/* ================================================================== server container screens */
/* the vanilla window types of SPacketOpenWindow (IInteractionObject.getGuiID / IInventory ids) */
enum {
    NW_CHEST, NW_CRAFTING, NW_FURNACE, NW_DISPENSER, NW_ENCHANT, NW_BREWING, NW_VILLAGER, NW_BEACON, NW_ANVIL,
    NW_HOPPER, NW_SHULKER, NW_HORSE, NW_UNKNOWN
};

typedef struct {
    int window_id;
    int type;
    int container_slots;         /* server slots [0, container_slots) */
    int serial;                  /* g_net.trade_serial seen by the merchant screen */
    char name[160];
    /* GuiMerchant */
    int selected;
    Button next, prev;
} NetWinExt;

static NetWinExt *ext(ContainerScreen *cs) { return cs->ext; }

static int window_type_of(const char *type) {
    struct { const char *id; int t; } static const MAP[] = {
        {"minecraft:chest", NW_CHEST}, {"minecraft:container", NW_CHEST}, {"minecraft:crafting_table", NW_CRAFTING},
        {"minecraft:furnace", NW_FURNACE}, {"minecraft:dispenser", NW_DISPENSER}, {"minecraft:dropper", NW_DISPENSER},
        {"minecraft:enchanting_table", NW_ENCHANT}, {"minecraft:brewing_stand", NW_BREWING},
        {"minecraft:villager", NW_VILLAGER}, {"minecraft:beacon", NW_BEACON}, {"minecraft:anvil", NW_ANVIL},
        {"minecraft:hopper", NW_HOPPER}, {"minecraft:shulker_box", NW_SHULKER}, {"EntityHorse", NW_HORSE},
    };
    for (size_t i = 0; i < sizeof MAP / sizeof MAP[0]; i++) if (!strcmp(type, MAP[i].id)) return MAP[i].t;
    return NW_UNKNOWN;
}

/* PlayerControllerMP.windowClick: apply the click locally, then send it with a fresh transaction id */
static void net_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    (void)g;
    NetWinExt *x = ext(cs);
    ItemStack clicked = container_slot_click(&cs->c, slot, button, type);
    net_send_click_window(x->window_id, slot, button, type, net_next_action_number(), &clicked);
    stack_free(&clicked);
    cs->c.dirty = 0;
}

/* EntityPlayerSP.closeScreen: one CPacketCloseWindow with the real window id (gui_inventory.c's generic
 * window-0 close is suppressed through g_net.close_suppress). */
static void net_win_close(ContainerScreen *cs, Game *g) {
    (void)g;
    net_send_close_window(ext(cs)->window_id);
    g_net.close_suppress = 1;
}

static int net_win_tick(ContainerScreen *cs, Game *g) {
    if (!net_in_play() || g_net.window_id != ext(cs)->window_id) {
        game_display_screen(g, NULL);
        return 1;
    }
    return 0;
}

static void bg_full(ContainerScreen *cs) {
    tex_bind(cs->texture);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
}

static void bg_simple(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    bg_full(cs);
}

static void fg_left(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    cs_draw_label(ext(cs)->name, 8, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static void fg_centered(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    const char *n = ext(cs)->name;
    cs_draw_label(n, cs->xsize / 2 - font_width(n) / 2, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

/* ---- chest / container / shulker box ---------------------------------------------------------------- */
static ItemStack transfer_generic(Container *c, int n) {
    NetWinExt *x = c->owner;
    return transfer_tile_then_player(c, n, x->container_slots, 0);
}

static void chest_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    int rows = (cs->ysize - 114) / 18;
    tex_bind("textures/gui/container/generic_54.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, rows * 18 + 17);
    gui_draw_tex(cs->left, cs->top + rows * 18 + 17, 0, 126, cs->xsize, 96);
}

/* ---- furnace ----------------------------------------------------------------------------------------- */
static void furnace_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    bg_full(cs);
    /* ContainerFurnace.fields: 0 burn time, 1 current item burn time, 2 cook time, 3 total cook time */
    int total = g_net.window_props[1] ? g_net.window_props[1] : 200;
    if (g_net.window_props[0] > 0) {
        int k = g_net.window_props[0] * 13 / total;
        gui_draw_tex(cs->left + 56, cs->top + 36 + 12 - k, 176, 12 - k, 14, k + 1);
    }
    int ct = g_net.window_props[3];
    int prog = ct == 0 || g_net.window_props[2] == 0 ? 0 : g_net.window_props[2] * 24 / ct;
    gui_draw_tex(cs->left + 79, cs->top + 34, 176, 14, prog + 1, 16);
}

/* ---- brewing stand ----------------------------------------------------------------------------------- */
static void brewing_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    static const int BUBBLES[7] = {29, 24, 20, 16, 11, 6, 0};
    bg_full(cs);
    int brew = g_net.window_props[0], fuel_value = g_net.window_props[1];
    int fuel = clampi((18 * fuel_value + 20 - 1) / 20, 0, 18);
    if (fuel > 0) gui_draw_tex(cs->left + 60, cs->top + 44, 176, 29, fuel, 4);
    if (brew > 0) {
        int k = (int)(28.0f * (1.0f - (float)brew / 400.0f));
        if (k > 0) gui_draw_tex(cs->left + 97, cs->top + 16, 176, 0, 9, k);
        k = BUBBLES[brew / 2 % 7];
        if (k > 0) gui_draw_tex(cs->left + 63, cs->top + 14 + 29 - k, 185, 29 - k, 12, k);
    }
}

/* ---- enchanting table -------------------------------------------------------------------------------- */
static void enchant_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    bg_full(cs);
    Player *p = g->player;
    for (int i = 0; i < 3; i++) {
        int level = g_net.window_props[i];
        int u = 0, v = 223 - i * 19;
        (void)u; (void)v;
        gui_draw_tex(cs->left + 60, cs->top + 14 + 19 * i, 0, 166, 108, 19);
        if (level == 0) continue;
        char num[8];
        snprintf(num, sizeof num, "%d", level);
        int enough = p && (p->xp_level >= level || p->is_creative) && !stack_empty(net_window_slot(g_net.window_id, 1));
        font_draw_shadow(num, (float)(cs->left + 62 + 20 - font_width(num)), (float)(cs->top + 16 + 19 * i + 7),
                         enough ? 0x80FF20u : 0x807F7Fu);
    }
}

static void enchant_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    net_handle_click(cs, g, slot, button, type);
}

/* GuiEnchantment.mouseClicked: the three rows are buttons, not slots (CPacketEnchantItem) */
static void enchant_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    for (int i = 0; i < 3; i++)
        if (cs_point_in_region(cs, 60, 14 + 19 * i, 108, 19, mx, my) && g_net.window_props[i] > 0) {
            net_send_enchant_item(ext(cs)->window_id, i);
            gui_play_click();
            return;
        }
    cs_mouse_down(s, g, mx, my, button);
}

/* ---- anvil ------------------------------------------------------------------------------------------- */
typedef struct { TextField name; } AnvilState;
static AnvilState g_anvil;

static void anvil_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    bg_full(cs);
    gui_draw_tex(cs->left + 59, cs->top + 20, 0, cs->ysize + (stack_empty(net_window_slot(g_net.window_id, 0)) ? 16 : 0), 110, 16);
    (void)g;
}

static void anvil_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)mx; (void)my;
    cs_draw_label(ext(cs)->name, 60, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
    int cost = g_net.window_props[0];
    if (cost > 0) {
        char num[16], text[80];
        snprintf(num, sizeof num, "%d", cost);
        snprintf(text, sizeof text, "%s", i18n_fmt("container.repair.cost", num));
        int color = 0x80FF20;
        if (!g->player || (g->player->xp_level < cost && !g->player->is_creative)) color = 0xFF6060;
        int x = cs->xsize - 8 - font_width(text);
        gui_draw_rect(x - 2, 67, cs->xsize - 6, 79, 0x4F000000u);
        font_draw_shadow(text, (float)x, 69.0f, (uint32_t)color);
    }
}

static void anvil_layout(ContainerScreen *cs, Game *g) {
    (void)g;
    textfield_init(&g_anvil.name, cs->left + 62, cs->top + 24, 103, 12, 35);
    g_anvil.name.bordered = 0;
    g_anvil.name.focused = 1;
}

static void anvil_key(Screen *s, Game *g, int key, uint32_t chr) {
    ContainerScreen *cs = s->data;
    if (key != KEY_ESCAPE && textfield_key(&g_anvil.name, key, chr)) {
        net_send_item_name(g_anvil.name.text);
        return;
    }
    cs_key(s, g, key, chr);
    (void)cs;
}

static void anvil_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    textfield_click(&g_anvil.name, mx, my, button);
    cs_mouse_down(s, g, mx, my, button);
}

static void anvil_draw(Screen *s, Game *g, int mx, int my, float partial) {
    cs_draw(s, g, mx, my, partial);
    glDisable(GL_DEPTH_TEST);
    textfield_draw(&g_anvil.name);
}

/* ---- beacon (TileEntityBeacon effects, confirmed with MC|Beacon) -------------------------------------- */
/* ContainerBeacon.fields: 0 levels, 1 primary potion id, 2 secondary potion id. Tier n unlocks EFFECTS[n]. */
static const struct { int id; const char *key; int tier; } BEACON_EFFECTS[] = {
    {1, "potion.moveSpeed", 1}, {3, "potion.digSpeed", 1},
    {11, "potion.damageResistance", 2}, {8, "potion.jump", 2},
    {5, "potion.damageBoost", 3},
};
#define BEACON_EFFECT_COUNT ((int)(sizeof BEACON_EFFECTS / sizeof BEACON_EFFECTS[0]))
#define BEACON_REGENERATION 10

static void beacon_button_rect(int index, int secondary, int *bx, int *by) {
    /* simplified GuiBeacon layout: primary effects in a 2 x 3 grid on the left, secondaries on the right */
    *bx = secondary ? 158 : 20 + (index % 2) * 26;
    *by = secondary ? 32 + index * 26 : 32 + (index / 2) * 26;
}

static void beacon_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    tex_bind("textures/gui/container/beacon.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    (void)g;
}

static void beacon_button(ContainerScreen *cs, int bx, int by, int enabled, int selected, const char *label) {
    uint32_t bg = !enabled ? 0x60303030u : selected ? 0xC04080C0u : 0xA0202020u;
    gui_draw_rect(cs->left + bx, cs->top + by, cs->left + bx + 22, cs->top + by + 22, bg);
    char trimmed[32];
    font_trim(label, 20, trimmed, sizeof trimmed);
    font_draw(trimmed, (float)(cs->left + bx + 1), (float)(cs->top + by + 7), enabled ? 0xFFFFFFu : 0x808080u);
}

static void beacon_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    cs_draw_label(i18n("tile.beacon.primary"), 20, 20);
    cs_draw_label(i18n("tile.beacon.secondary"), 158, 20);
    char levels[96];
    snprintf(levels, sizeof levels, "%s: %d", i18n("container.beacon"), g_net.window_props[0]);
    cs_draw_label(levels, 8, cs->ysize - 96 + 2);
}

static void beacon_draw_buttons(ContainerScreen *cs) {
    int levels = g_net.window_props[0], primary = g_net.window_props[1], secondary = g_net.window_props[2];
    int payment = !stack_empty(net_window_slot(g_net.window_id, 0));
    for (int i = 0; i < BEACON_EFFECT_COUNT; i++) {
        int bx, by;
        beacon_button_rect(i, 0, &bx, &by);
        beacon_button(cs, bx, by, levels >= BEACON_EFFECTS[i].tier, primary == BEACON_EFFECTS[i].id, i18n(BEACON_EFFECTS[i].key));
    }
    int bx, by;
    beacon_button_rect(0, 1, &bx, &by);
    beacon_button(cs, bx, by, levels >= 4 && primary > 0, secondary == BEACON_REGENERATION, i18n("potion.regeneration"));
    beacon_button_rect(1, 1, &bx, &by);
    beacon_button(cs, bx, by, levels >= 4 && primary > 0, secondary == primary && primary > 0, "II");
    /* done / cancel */
    beacon_button_rect(2, 1, &bx, &by);
    beacon_button(cs, bx, by, primary > 0 && payment, 0, i18n("gui.done"));
}

static void beacon_screen_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    gui_draw_default_background(g);
    cs_draw_container(cs, g, mx, my, partial);
    beacon_draw_buttons(cs);
    cs_render_hovered_tooltip(cs, g, mx, my);
}

static void beacon_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    int levels = g_net.window_props[0], primary = g_net.window_props[1];
    for (int i = 0; i < BEACON_EFFECT_COUNT; i++) {
        int bx, by;
        beacon_button_rect(i, 0, &bx, &by);
        if (cs_point_in_region(cs, bx, by, 22, 22, mx, my) && levels >= BEACON_EFFECTS[i].tier) {
            g_net.window_props[1] = BEACON_EFFECTS[i].id;
            gui_play_click();
            return;
        }
    }
    int bx, by;
    beacon_button_rect(0, 1, &bx, &by);
    if (cs_point_in_region(cs, bx, by, 22, 22, mx, my) && levels >= 4 && primary > 0) {
        g_net.window_props[2] = BEACON_REGENERATION;
        gui_play_click();
        return;
    }
    beacon_button_rect(1, 1, &bx, &by);
    if (cs_point_in_region(cs, bx, by, 22, 22, mx, my) && levels >= 4 && primary > 0) {
        g_net.window_props[2] = primary;
        gui_play_click();
        return;
    }
    beacon_button_rect(2, 1, &bx, &by);
    if (cs_point_in_region(cs, bx, by, 22, 22, mx, my) && primary > 0 && !stack_empty(net_window_slot(g_net.window_id, 0))) {
        net_send_beacon(primary, g_net.window_props[2]);
        gui_play_click();
        game_display_screen(g, NULL);
        return;
    }
    cs_mouse_down(s, g, mx, my, button);
}

/* ---- horse / minecart -------------------------------------------------------------------------------- */
static void horse_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    tex_bind("textures/gui/container/horse.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    int chest_slots = ext(cs)->container_slots - 2;
    for (int i = 0; i < chest_slots; i++)
        gui_draw_tex(cs->left + 79 + (i % 5) * 18, cs->top + 18 + (i / 5) * 18, 0, cs->ysize, 18, 18);
    gui_draw_tex(cs->left + 7, cs->top + 35 - 18, 18, cs->ysize, 18, 18);
}

/* ---- merchant (GuiMerchant, driven by MC|TrList / MC|TrSel) ------------------------------------------ */
static void merchant_layout(ContainerScreen *cs, Game *g) {
    (void)g;
    NetWinExt *x = ext(cs);
    button_init(&x->next, 1, cs->left + 120 + 27, cs->top + 24, 12, 19, "");
    button_init(&x->prev, 2, cs->left + 36 - 19, cs->top + 24, 12, 19, "");
}

static void merchant_arrow(Button *b, int forward, int mx, int my) {
    if (!b->visible) return;
    tex_bind("textures/gui/container/villager.png");
    glColor4f(1, 1, 1, 1);
    int hovered = button_hit(b, mx, my);
    int u = forward ? 0 : 0, v = 176 + (b->enabled ? (hovered ? 19 : 0) : 38);
    gui_draw_tex(b->x, b->y, u + (forward ? 0 : 12), v, 12, 19);
}

static void merchant_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)partial;
    NetWinExt *x = ext(cs);
    tex_bind("textures/gui/container/villager.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    int count = g_net.trade_count;
    int disabled = count > 0 && x->selected >= 0 && x->selected < count && g_net.trades[x->selected].disabled;
    gui_draw_tex(cs->left + 83, cs->top + 21, disabled ? 25 : 0, 176 + 38, 28, 21);
    x->next.visible = x->prev.visible = count > 1;
    x->next.enabled = x->selected < count - 1;
    x->prev.enabled = x->selected > 0;
    merchant_arrow(&x->next, 1, mx, my);
    merchant_arrow(&x->prev, 0, mx, my);
}

static void merchant_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    const char *n = ext(cs)->name;
    cs_draw_label(n, cs->xsize / 2 - font_width(n) / 2, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static void merchant_select(ContainerScreen *cs, int index) {
    NetWinExt *x = ext(cs);
    if (index < 0 || index >= g_net.trade_count || index == x->selected) return;
    x->selected = index;
    net_send_trade_select(index);
    gui_play_click();
}

static void merchant_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    NetWinExt *x = ext(cs);
    if (x->next.visible && button_hit(&x->next, mx, my)) { merchant_select(cs, x->selected + 1); return; }
    if (x->prev.visible && button_hit(&x->prev, mx, my)) { merchant_select(cs, x->selected - 1); return; }
    cs_mouse_down(s, g, mx, my, button);
}

static int merchant_tick(ContainerScreen *cs, Game *g) {
    NetWinExt *x = ext(cs);
    if (net_win_tick(cs, g)) return 1;
    if (x->serial != g_net.trade_serial) {           /* a new MC|TrList arrived: clamp the selection */
        x->serial = g_net.trade_serial;
        if (x->selected >= g_net.trade_count) x->selected = g_net.trade_count > 0 ? g_net.trade_count - 1 : 0;
    }
    return 0;
}

static void cs_wheel_noop(Screen *s, Game *g, int delta) { (void)s; (void)g; (void)delta; }

static const ScreenClass MERCHANT_CLASS = {
    "GuiMerchant", cs_init, cs_draw, cs_tick, cs_key, merchant_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0
};
static const ScreenClass ENCHANT_CLASS = {
    "GuiEnchantment", cs_init, cs_draw, cs_tick, cs_key, enchant_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0
};
static const ScreenClass ANVIL_CLASS = {
    "GuiRepair", cs_init, anvil_draw, cs_tick, anvil_key, anvil_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0
};
static const ScreenClass BEACON_CLASS = {
    "GuiBeacon", cs_init, beacon_screen_draw, cs_tick, cs_key, beacon_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0
};

/* ---- the factory -------------------------------------------------------------------------------------- */
static void add_server_slots(Container *c, int n, const int *xy) {
    for (int i = 0; i < n; i++) {
        ItemStack *st = net_window_slot(g_net.window_id, i);
        if (!st) break;
        container_add(c, st, INV_TILE, i, xy[i * 2], xy[i * 2 + 1], SK_NORMAL);
    }
}

static Screen *build_window(Game *g, int window_id, const char *type, const char *title, int slots) {
    if (!g->player || !net_in_play()) return NULL;
    int t = window_type_of(type);
    if (t == NW_UNKNOWN) return NULL;
    ContainerScreen *cs = container_screen_alloc(t);
    NetWinExt *x = xcalloc(1, sizeof *x);
    cs->ext = x;
    x->window_id = window_id;
    x->type = t;
    x->serial = g_net.trade_serial;
    snprintf(x->name, sizeof x->name, "%s", title && title[0] ? title : type);
    cs->handle_click = net_handle_click;
    cs->on_close = net_win_close;
    cs->on_tick = net_win_tick;
    cs->draw_bg = bg_simple;
    cs->draw_fg = fg_centered;
    Container *c = &cs->c;
    c->owner = x;
    const ScreenClass *cls = NULL;
    int coords[54 * 2];

    switch (t) {
    case NW_CHEST: case NW_SHULKER: {
        int rows = slots / 9;
        if (rows < 1) rows = 1;
        if (rows > 6) rows = 6;
        x->container_slots = rows * 9;
        cs->ysize = 114 + rows * 18;
        for (int i = 0; i < rows * 9; i++) { coords[i * 2] = 8 + (i % 9) * 18; coords[i * 2 + 1] = 18 + (i / 9) * 18; }
        add_server_slots(c, rows * 9, coords);
        container_add_player_inventory(c, g->player, 8, 103 + (rows - 4) * 18);
        cs->draw_bg = t == NW_CHEST ? chest_bg : bg_simple;
        cs->texture = "textures/gui/container/shulker_box.png";
        cs->draw_fg = fg_left;
        c->transfer = transfer_generic;
        break;
    }
    case NW_CRAFTING: {
        static const int XY[10 * 2] = {124, 35, 30, 17, 48, 17, 66, 17, 30, 35, 48, 35, 66, 35, 30, 53, 48, 53, 66, 53};
        x->container_slots = 10;
        add_server_slots(c, 10, XY);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/crafting_table.png";
        cs->draw_fg = fg_left;
        break;
    }
    case NW_FURNACE: {
        static const int XY[3 * 2] = {56, 17, 56, 53, 116, 35};
        x->container_slots = 3;
        add_server_slots(c, 3, XY);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/furnace.png";
        cs->draw_bg = furnace_bg;
        break;
    }
    case NW_DISPENSER: {
        x->container_slots = 9;
        for (int i = 0; i < 9; i++) { coords[i * 2] = 62 + (i % 3) * 18; coords[i * 2 + 1] = 17 + (i / 3) * 18; }
        add_server_slots(c, 9, coords);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/dispenser.png";
        c->transfer = transfer_generic;
        break;
    }
    case NW_HOPPER: {
        static const int XY[5 * 2] = {44, 20, 62, 20, 80, 20, 98, 20, 116, 20};
        x->container_slots = 5;
        cs->ysize = 133;
        add_server_slots(c, 5, XY);
        container_add_player_inventory(c, g->player, 8, 51);
        cs->texture = "textures/gui/container/hopper.png";
        cs->draw_fg = fg_left;
        c->transfer = transfer_generic;
        break;
    }
    case NW_BREWING: {
        static const int XY[5 * 2] = {56, 51, 79, 58, 102, 51, 79, 17, 17, 17};
        x->container_slots = 5;
        add_server_slots(c, 5, XY);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/brewing_stand.png";
        cs->draw_bg = brewing_bg;
        break;
    }
    case NW_ENCHANT: {
        static const int XY[2 * 2] = {15, 47, 35, 47};
        x->container_slots = 2;
        add_server_slots(c, 2, XY);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/enchanting_table.png";
        cs->draw_bg = enchant_bg;
        cs->handle_click = enchant_click;
        cls = &ENCHANT_CLASS;
        break;
    }
    case NW_ANVIL: {
        static const int XY[3 * 2] = {27, 47, 76, 47, 134, 47};
        x->container_slots = 3;
        add_server_slots(c, 3, XY);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/anvil.png";
        cs->draw_bg = anvil_bg;
        cs->draw_fg = anvil_fg;
        cs->layout = anvil_layout;
        cls = &ANVIL_CLASS;
        break;
    }
    case NW_BEACON: {
        static const int XY[1 * 2] = {136, 110};
        x->container_slots = 1;
        cs->xsize = 230;
        cs->ysize = 219;
        add_server_slots(c, 1, XY);
        container_add_player_inventory(c, g->player, 36, 137);
        cs->draw_bg = beacon_bg;
        cs->draw_fg = beacon_fg;
        cls = &BEACON_CLASS;
        break;
    }
    case NW_VILLAGER: {
        static const int XY[3 * 2] = {36, 53, 62, 53, 120, 53};
        x->container_slots = 3;
        add_server_slots(c, 3, XY);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->draw_bg = merchant_bg;
        cs->draw_fg = merchant_fg;
        cs->layout = merchant_layout;
        cs->on_tick = merchant_tick;
        cls = &MERCHANT_CLASS;
        break;
    }
    case NW_HORSE: {
        int n = slots > 0 ? slots : 2;
        if (n > 19) n = 19;
        x->container_slots = n;
        coords[0] = 8; coords[1] = 18;
        coords[2] = 8; coords[3] = 36;
        for (int i = 2; i < n; i++) { coords[i * 2] = 80 + ((i - 2) % 5) * 18; coords[i * 2 + 1] = 18 + ((i - 2) / 5) * 18; }
        add_server_slots(c, n, coords);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->draw_bg = horse_bg;
        cs->draw_fg = fg_left;
        c->transfer = transfer_generic;
        break;
    }
    default: break;
    }
    return screen_new(cls ? cls : &CONTAINER_SCREEN_CLASS, cs);
}

static Screen *factory(Game *g, int window_id, const char *type, const char *title, int slots) {
    Screen *s = build_window(g, window_id, type, title, slots);
    if (!s) log_warn("net: unsupported container type '%s'", type);
    return s;
}

/* ================================================================== hooks installed on the connection */
static struct {
    char text[512];
    NetTextEvent events[8];
    int count;
} g_chat_events[64];
static int g_chat_event_head;

static void hook_chat_events(Game *g, int type, const char *formatted, const NetTextEvent *events, int count) {
    (void)g;
    if (type == 2 || count <= 0) return;                 /* action bar lines are not clickable */
    int i = g_chat_event_head++ % 64;
    snprintf(g_chat_events[i].text, sizeof g_chat_events[i].text, "%s", formatted);
    g_chat_events[i].count = count > 8 ? 8 : count;
    memcpy(g_chat_events[i].events, events, sizeof events[0] * (size_t)g_chat_events[i].count);
}

static void hook_trade_list(Game *g, int window_id) {
    (void)g; (void)window_id;
}

/* SoundHandler.stop(sound, SoundCategory.getByName(category)): unknown category names mean "any category" */
static void hook_stop_sound(Game *g, const char *category, const char *sound) {
    static const char *const NAMES[SC_COUNT] = {"master", "music", "record", "weather", "block", "hostile", "neutral",
                                                "player", "ambient", "voice"};
    (void)g;
    int cat = -1;
    for (int i = 0; i < SC_COUNT; i++) if (!strcmp(NAMES[i], category)) cat = i;
    sound_stop(sound, cat);
}

/* SPacketTitle -> GuiIngame (gui.c) */
static void hook_display_title(Game *g, const char *title, const char *subtitle, int fade_in, int stay, int fade_out) {
    (void)g;
    hud_display_title(title, subtitle, fade_in, stay, fade_out);
}

static void hook_overlay_message(Game *g, const char *text) { hud_set_overlay_message(g, text, 0); }

/* SPacketChangeGameState 4 with value 0: GuiDownloadTerrain until the server's Respawn / position arrive */
static void hook_download_terrain(Game *g) { game_display_screen(g, screen_loading(i18n("multiplayer.downloadingTerrain"))); }

/* MC|BOpen -> EntityPlayerSP.openBook */
static void hook_open_book(Game *g, int hand) {
    if (g && g->player) book_open(g->player, hand, 0);
}

/* GameSettings.getKeyDisplayString for TextComponentKeybind */
static const char *keybind_display(const char *id) {
    for (int i = 0; i < KB_COUNT; i++)
        if (g_options.keys[i].name && !strcmp(g_options.keys[i].name, id)) return key_display_name(g_options.keys[i].code);
    return NULL;
}

void net_gui_init(void) {
    net_container_screen_factory = factory;
    net_keybind_name = keybind_display;
    g_net_hooks.chat_events = hook_chat_events;
    g_net_hooks.trade_list = hook_trade_list;
    g_net_hooks.stop_sound = hook_stop_sound;
    g_net_hooks.open_book = hook_open_book;
    g_net_hooks.download_terrain = hook_download_terrain;
    g_net_hooks.display_title = hook_display_title;
    g_net_hooks.overlay_message = hook_overlay_message;
    g_chat_event_head = 0;
    memset(g_chat_events, 0, sizeof g_chat_events);
}

/* ================================================================== GuiPlayerTabOverlay */
static int cmp_players(const void *a, const void *b) {
    const NetPlayerInfo *pa = a, *pb = b;
    if (pa->game_mode == 3 && pb->game_mode != 3) return 1;      /* spectators last */
    if (pb->game_mode == 3 && pa->game_mode != 3) return -1;
    return strcmp(pa->name, pb->name);
}

static void draw_ping(int ping, int x, int y) {
    int bars = ping < 0 ? 5 : ping < 150 ? 0 : ping < 300 ? 1 : ping < 600 ? 2 : ping < 1000 ? 3 : 4;
    tex_bind(ICONS);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(x, y, 0, 176 + bars * 8, 10, 8);
}

void net_tab_overlay_draw(Game *g) {
    if (!net_in_play() || g_net.player_count <= 0) return;
    NetPlayerInfo list[128];
    int n = g_net.player_count > 128 ? 128 : g_net.player_count;
    memcpy(list, g_net.players, sizeof list[0] * (size_t)n);
    qsort(list, (size_t)n, sizeof list[0], cmp_players);

    /* GuiPlayerTabOverlay.renderPlayerlist: at most 20 rows per column */
    int rows = n, columns = 1;
    while (rows > 20) {
        columns++;
        rows = (n + columns - 1) / columns;
    }
    int name_width = 0;
    char labels[128][256];
    for (int i = 0; i < n; i++) {
        if (list[i].display[0]) snprintf(labels[i], sizeof labels[i], "%s", list[i].display);
        else net_team_decorate(list[i].name, labels[i], sizeof labels[i]);
        int w = font_width(labels[i]);
        if (w > name_width) name_width = w;
    }
    const NetObjective *list_obj = net_display_objective(0);
    int score_width = list_obj ? 20 : 0;
    int column_width = name_width + 13 + score_width + 13;
    int total = column_width * columns + (columns - 1) * 5;
    int left = (g->scaled_width - total) / 2;
    int top = 10;

    char header[1024], footer[1024];
    int header_lines = 0, footer_lines = 0;
    if (g_net.tab_header[0]) header_lines = font_wrap(g_net.tab_header, g->scaled_width - 50, header, sizeof header);
    if (g_net.tab_footer[0]) footer_lines = font_wrap(g_net.tab_footer, g->scaled_width - 50, footer, sizeof footer);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    int y = top;
    if (header_lines > 0) {
        gui_draw_rect(left - 1, y - 1, left + total + 1, y + header_lines * 9, 0x20000000u);
        const char *p = header;
        for (int i = 0; i < header_lines; i++) {
            char line[256];
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len >= sizeof line) len = sizeof line - 1;
            memcpy(line, p, len);
            line[len] = 0;
            font_draw_shadow(line, (float)(g->scaled_width / 2 - font_width(line) / 2), (float)y, 0xFFFFFFFFu);
            y += 9;
            p = nl ? nl + 1 : p + len;
        }
        y += 1;
    }
    int body_top = y;
    for (int i = 0; i < n; i++) {
        int col = i / rows, row = i % rows;
        int x = left + col * (column_width + 5);
        int ry = body_top + row * 9;
        gui_draw_rect(x, ry, x + column_width, ry + 8, 0x20000000u);
        font_draw_shadow(labels[i], (float)(x + 1), (float)ry, 0xFFFFFFFFu);
        if (list_obj) {
            int value;
            if (net_score_value(list[i].name, list_obj->name, &value)) {
                char num[16];
                snprintf(num, sizeof num, "%d", value);
                font_draw_shadow(num, (float)(x + column_width - 13 - font_width(num)), (float)ry, 0xFFFF55FFu);
            }
        }
        draw_ping(list[i].ping, x + column_width - 11, ry);
    }
    y = body_top + rows * 9 + 1;
    if (footer_lines > 0) {
        gui_draw_rect(left - 1, y, left + total + 1, y + footer_lines * 9 + 1, 0x20000000u);
        const char *p = footer;
        for (int i = 0; i < footer_lines; i++) {
            char line[256];
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len >= sizeof line) len = sizeof line - 1;
            memcpy(line, p, len);
            line[len] = 0;
            font_draw_shadow(line, (float)(g->scaled_width / 2 - font_width(line) / 2), (float)(y + 1), 0xFFFFFFFFu);
            y += 9;
            p = nl ? nl + 1 : p + len;
        }
    }
    glDisable(GL_BLEND);
}

/* ================================================================== GuiIngame.renderScoreboard (sidebar) */
/* GuiBossOverlay.renderBossHealth for SPacketUpdateBossInfo bars, in the order the server added them (LinkedHashMap);
 * stops once the next bar would start below a third of the screen. */
/* GuiBossOverlay.shouldDarkenSky / shouldPlayEndBossMusic / shouldCreateFog: any bar with the flag */
int net_boss_overlay_flags(void) {
    int f = 0;
    for (int i = 0; i < NET_MAX_BOSS_BARS; i++) if (g_net.boss_bars[i].used) f |= g_net.boss_bars[i].flags;
    return f;
}

void net_boss_overlay_draw(Game *g) {
    const NetBossBar *order[NET_MAX_BOSS_BARS];
    int n = 0;
    for (int i = 0; i < NET_MAX_BOSS_BARS; i++) {
        const NetBossBar *b = &g_net.boss_bars[i];
        if (!b->used) continue;
        int j = n++;
        while (j > 0 && order[j - 1]->serial > b->serial) { order[j] = order[j - 1]; j--; }
        order[j] = b;
    }
    if (!n) return;
    int sw = g->scaled_width, y = 12;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (int k = 0; k < n; k++) {
        const NetBossBar *b = order[k];
        int x = sw / 2 - 91, color = b->color >= 0 && b->color < 7 ? b->color : 0, overlay = b->overlay >= 0 && b->overlay < 5 ? b->overlay : 0;
        glColor4f(1, 1, 1, 1);
        tex_bind("textures/gui/bars.png");
        gui_draw_tex(x, y, 0, color * 5 * 2, 182, 5);
        if (overlay > 0) gui_draw_tex(x, y, 0, 80 + (overlay - 1) * 5 * 2, 182, 5);
        int w = (int)(b->percent * 183.0f);
        if (w > 0) {
            gui_draw_tex(x, y, 0, color * 5 * 2 + 5, w, 5);
            if (overlay > 0) gui_draw_tex(x, y, 0, 80 + (overlay - 1) * 5 * 2 + 5, w, 5);
        }
        font_draw_shadow(b->name, (float)(sw / 2 - font_width(b->name) / 2), (float)(y - 9), 0xFFFFFF);
        y += 10 + 9;
        if (y >= g->scaled_height / 3) break;
    }
    tex_bind("textures/gui/icons.png");
    glColor4f(1, 1, 1, 1);
}

void net_scoreboard_draw(Game *g) {
    if (!net_in_play()) return;
    net_boss_overlay_draw(g);
    const NetObjective *o = net_sidebar_objective();
    if (!o) return;
    const NetScore *rows[15];
    int n = net_sidebar_rows(rows, 15);
    if (n == 0) return;
    int width = font_width(o->display);
    char values[15][16];
    for (int i = 0; i < n; i++) {
        char decorated[320];
        net_team_decorate(rows[i]->entry, decorated, sizeof decorated);
        snprintf(values[i], sizeof values[i], "%d", rows[i]->value);
        int w = font_width(decorated) + font_width(": ") + font_width(values[i]);
        if (w > width) width = w;
    }
    int bottom = g->scaled_height / 2 + n * 9 / 2;
    int right = g->scaled_width - 3;
    int left = right - width - 2;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (int i = 0; i < n; i++) {
        int y = bottom - (i + 1) * 9;
        char decorated[320];
        net_team_decorate(rows[i]->entry, decorated, sizeof decorated);
        gui_draw_rect(left - 2, y, right, y + 9, 0x50000000u);
        font_draw(decorated, (float)left, (float)y, 0x00FFFFFFu | 0xFF000000u);
        font_draw(values[i], (float)(right - font_width(values[i])), (float)y, 0xFFFF5555u);
        if (i == n - 1) {   /* the title sits above the top row */
            int ty = y - 9;
            gui_draw_rect(left - 2, ty, right, ty + 9, 0x60000000u);
            font_draw(o->display, (float)(left + width / 2 - font_width(o->display) / 2), (float)ty, 0xFFFFFFFFu);
        }
    }
    glDisable(GL_BLEND);
}

/* ================================================================== chat click / hover events */
/* GuiNewChat.getChatComponent: hud_chat_line_at (gui.c) maps the mouse to a chat message and a pixel column in it. */
/* byte offset in a formatted string at pixel x (FontRenderer.trimStringToWidth) */
static int byte_offset_at(const char *s, int x) {
    char buf[512];
    for (size_t n = 0; n < sizeof buf - 1 && s[n]; n++) {
        memcpy(buf, s, n + 1);
        buf[n + 1] = 0;
        if (font_width(buf) > x) return (int)n;
    }
    return (int)strlen(s);
}

static const NetTextEvent *event_at(Game *g, int mouse_x, int mouse_y) {
    int col = 0;
    int line = hud_chat_line_at(g, mouse_x, mouse_y, &col);   /* gui.c: the drawn (wrapped, scaled) chat layout */
    if (line < 0) return NULL;
    const char *text = g->chat[line].text;
    for (int k = 0; k < 64; k++) {
        if (!g_chat_events[k].count || strcmp(g_chat_events[k].text, text)) continue;
        int off = byte_offset_at(text, col);
        for (int e = 0; e < g_chat_events[k].count; e++) {
            const NetTextEvent *ev = &g_chat_events[k].events[e];
            if (off >= ev->start && off < ev->end) return ev;
        }
        return NULL;
    }
    return NULL;
}

int net_chat_hover(Game *g, int mouse_x, int mouse_y, char *out, size_t n) {
    if (!net_in_play()) return 0;
    const NetTextEvent *ev = event_at(g, mouse_x, mouse_y);
    if (!ev || !ev->hover[0]) return 0;
    snprintf(out, n, "%s", ev->hover);
    return 1;
}

int net_chat_click(Game *g, int mouse_x, int mouse_y) {
    if (!net_in_play()) return 0;
    const NetTextEvent *ev = event_at(g, mouse_x, mouse_y);
    if (!ev) return 0;
    switch (ev->click) {
    case NET_CLICK_RUN_COMMAND:
        net_send_chat(ev->value);
        return 1;
    case NET_CLICK_SUGGEST_COMMAND:
        game_display_screen(g, screen_chat(ev->value));
        return 1;
    case NET_CLICK_OPEN_URL:
        /* GuiScreen.handleComponentClick opens a browser; this client never launches one */
        game_chat(g, "%s%s", SECT "7", ev->value);
        return 1;
    default:
        return 0;
    }
}

