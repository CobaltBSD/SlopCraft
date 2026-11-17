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
 *   chat components     the click and hover (show_text) events of the received chat lines, looked up by GuiChat
 *                       (gui_chat.c runs GuiScreen.handleComponentClick), and CPacketTabComplete driven completion
 *                       for the chat input.
 *
 * Nothing but the chat component lookup is reachable in single player: the other entry points return early unless
 * net_in_play(). */
#include "net.h"
#include "skins.h"   /* rendering (rnd) */
#include "gui.h"
#include "mods.h"          /* [luagui] RenderGameOverlayEvent.BossInfo */
#include "gui_container.h"
#include "gui_screens.h"
#include "textures.h"
#include "options.h"
#include "platform.h"
#include "audio.h"          /* sound_stop (MC|StopSound) */
#include "events.h"         /* SoundCategory */
#include "maps.h"           /* book_open (MC|BOpen) */
#include "stats.h"          /* GuiStats.onStatsUpdated */
#include "scoreboard.h"     /* single player scoreboard mirror and player name (commands agent) */
#include "gui_enchant.h"     /* ContainerRepair.updateRepairOutput, run on this side too (see the anvil below) */
#include "entity_internal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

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
    int current_recipe;          /* [entities] InventoryMerchant.currentRecipe (index into g_net.trades, -1 none) */
    int recipe_index;            /* [entities] InventoryMerchant.currentRecipeIndex (set by the MC|TrSel buttons) */
    int resetting;
    /* r4: a window the client made itself (a mod's displayGuiScreen(new GuiCrafting(...)), no server window behind
     * it): its own slots are the client's container's, kept here, and never the server's */
    ItemStack *local;
} NetWinExt;

static NetWinExt *ext(ContainerScreen *cs) { return cs->ext; }

static void net_win_close(ContainerScreen *cs, Game *g);

const char *net_gui_vanilla_container(const Screen *s, int geom[4]) {
    static const char *const BY_TYPE[] = {
        [NW_CHEST] = "GuiChest", [NW_CRAFTING] = "GuiCrafting", [NW_FURNACE] = "GuiFurnace", [NW_DISPENSER] = "GuiDispenser",
        [NW_ENCHANT] = "GuiEnchantment", [NW_BREWING] = "GuiBrewingStand", [NW_VILLAGER] = "GuiMerchant",
        [NW_BEACON] = "GuiBeacon", [NW_ANVIL] = "GuiRepair", [NW_HOPPER] = "GuiHopper", [NW_SHULKER] = "GuiShulkerBox",
        [NW_HORSE] = "GuiScreenHorseInventory",
    };
    const char *n = s && s->cls ? s->cls->name : NULL;
    const char *vanilla = NULL;
    ContainerScreen *cs;
    if (!n || !s->data || (strcmp(n, "GuiContainer") && strcmp(n, "GuiContainerCreative") && strcmp(n, "GuiMerchant")
                           && strcmp(n, "GuiEnchantment") && strcmp(n, "GuiRepair") && strcmp(n, "GuiBeacon"))) return NULL;
    cs = s->data;
    if (cs->kind == -1) vanilla = "GuiInventory";
    else if (cs->kind == -2) vanilla = "GuiContainerCreative";
    else if (cs->on_close == net_win_close && cs->ext) {
        int t = ext(cs)->type;
        if (t >= 0 && t < NW_UNKNOWN) vanilla = BY_TYPE[t];
    }
    if (!vanilla) return NULL;
    geom[0] = cs->left; geom[1] = cs->top; geom[2] = cs->xsize; geom[3] = cs->ysize;
    return vanilla;
}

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
static RecipeBook *g_craft_book;   /* the crafting table's GuiRecipeBook (NW_CRAFTING, below) */
static void craft_book_sync(ContainerScreen *cs);

static void net_win_close(ContainerScreen *cs, Game *g) {
    (void)g;
    if (ext(cs)->type == NW_CRAFTING) { recipe_book_free(g_craft_book); g_craft_book = NULL; }
    if (ext(cs)->local) {
        /* r4: ContainerWorkbench.onContainerClosed clears the grid only where !world.isRemote: the client's copy goes */
        for (int i = 0; i < ext(cs)->container_slots; i++) stack_free(&ext(cs)->local[i]);
        free(ext(cs)->local);
        ext(cs)->local = NULL;
    }
    net_send_close_window(ext(cs)->window_id);
    g_net.close_suppress = 1;
}

static int net_win_tick(ContainerScreen *cs, Game *g) {
    if (!net_in_play() || g_net.window_id != ext(cs)->window_id) {
        game_display_screen(g, NULL);
        return 1;
    }
    if (ext(cs)->type == NW_CRAFTING && g_craft_book) {   /* GuiCrafting.updateScreen: recipeBookGui.tick() */
        craft_book_sync(cs);
        recipe_book_tick(g_craft_book, cs, g);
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

/* ---- crafting table: GuiCrafting and its GuiRecipeBook ------------------------------------------------
 * The window's result (slot 0) and 3x3 grid (slots 1-9) are the server's; the book reads them through a CraftState
 * that mirrors them (what is in the grid counts as being at hand, and the ghost recipe is drawn over slots 1-9),
 * and places a recipe by asking the server (CPacketPlaceRecipe for this window, gui_recipebook.c). The button is
 * GuiCrafting's id 10 at (guiLeft + 5, height / 2 - 49), its texture the crafting table's at (0, 168). */
static CraftState g_craft_view = {.w = 3, .h = 3, .first_grid_slot = 1};

/* the window's own slot k: the server's, or the client's own (a window the client made, r4) */
static ItemStack *win_slot(ContainerScreen *cs, int k) {
    if (ext(cs)->local) return k >= 0 && k < ext(cs)->container_slots ? &ext(cs)->local[k] : NULL;
    return net_window_slot(ext(cs)->window_id, k);
}

/* the server's stacks as the view's - shallow copies, owned by the window (never freed through the view) */
static void craft_book_sync(ContainerScreen *cs) {
    const ItemStack *st;
    for (int i = 0; i < 9; i++) {
        st = win_slot(cs, 1 + i);
        if (st) g_craft_view.grid[i] = *st;
        else memset(&g_craft_view.grid[i], 0, sizeof g_craft_view.grid[i]);
    }
    st = win_slot(cs, 0);
    if (st) g_craft_view.result = *st;
    else memset(&g_craft_view.result, 0, sizeof g_craft_view.result);
}

static void craft_book_button_pos(ContainerScreen *cs, Game *g, int *x, int *y) {
    *x = cs->left + 5;
    *y = g->scaled_height / 2 - 49;
}

static void craft_layout(ContainerScreen *cs, Game *g) {
    if (g_craft_book) {
        int bx, by;
        cs->left = recipe_book_layout(g_craft_book, cs, g, g->scaled_width, g->scaled_height);
        craft_book_button_pos(cs, g, &bx, &by);
        cs_book_button_init(cs, bx, by);
    }
}

/* GuiCrafting.actionPerformed: the recipe button toggles the book ([forgegui3] a mod's button of its id too) */
static void craft_book_action(Screen *s, Game *g, Button *act) {
    ContainerScreen *cs = s->data;
    if (act->id != 10) return;
    recipe_book_toggle(g_craft_book, cs, g);
    craft_book_button_pos(cs, g, &cs->book_button.x, &cs->book_button.y);
}

/* GuiCrafting.mouseClicked: the recipe book first; it taking the press, or a narrow screen's open book, returns before
 * super.mouseClicked - [forgegui4] no button of the list is pressed then, the mods' neither; then the buttons */
static int craft_pre_click(ContainerScreen *cs, Game *g, int mx, int my, int button) {
    if (!g_craft_book) return 0;
    craft_book_sync(cs);
    int r = recipe_book_mouse_down(g_craft_book, cs, g, mx, my, button);
    if (r == 1 || (recipe_book_narrow(g_craft_book) && recipe_book_visible(g_craft_book))) { screen_press_consumed(); return 1; }
    /* super.mouseClicked: the loop, then - [forgegui5] whatever it did - the slot code (cs_mouse_down) */
    if (cs_book_button_press(cs, mx, my, button, craft_book_action) == 2) return 1;
    return 0;
}

/* GuiCrafting.handleMouseClick: PlayerControllerMP.windowClick, then recipeBookGui.slotClicked(slot) - the ghost
 * recipe dropped for a click on a slot (not on none: -999 outside the window) numbered up to 9 */
static void craft_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    net_handle_click(cs, g, slot, button, type);
    if (slot >= 0) recipe_book_slot_clicked(g_craft_book, slot);
}

static int craft_pre_key(ContainerScreen *cs, Game *g, int key, uint32_t chr) {
    return g_craft_book && recipe_book_key(g_craft_book, cs, g, key, chr);
}

static void craft_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)partial;
    if (g_craft_book) {
        craft_book_sync(cs);
        recipe_book_draw(g_craft_book, cs, g, mx, my);
    }
    bg_full(cs);
    if (g_craft_book) cs_book_button_draw(cs, cs->texture, 0, 168, mx, my);
}

static void craft_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    cs_draw_label(i18n("container.crafting"), 28, 6);   /* GuiCrafting.drawGuiContainerForegroundLayer */
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
    if (!g_craft_book) return;
    glPushMatrix();                                      /* the foreground is translated by guiLeft/guiTop */
    glTranslatef((float)-cs->left, (float)-cs->top, 0.0f);
    recipe_book_draw_ghost(g_craft_book, cs, g);
    recipe_book_draw_tooltip(g_craft_book, cs, g, mx, my);
    glPopMatrix();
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

/* ---- enchanting table (GuiEnchantment over the client's ContainerEnchantment) ----------------------------------
 * The window properties are the container's fields: 0..2 the levels, 3 the xp seed, 4..6 the clues, 7..9 the clue
 * levels (ContainerEnchantment.updateProgressBar). The book, the offers in the standard galactic alphabet, the
 * tooltips and the click rule are GuiEnchantment's (gui_enchant.c's view, as the local table draws them). */
static EnchantView g_net_ench;

static void net_ench_sync(void) {
    for (int i = 0; i < 3; i++) {
        g_net_ench.levels[i] = g_net.window_props[i];
        g_net_ench.clue[i] = g_net.window_props[4 + i];
        g_net_ench.world_clue[i] = g_net.window_props[7 + i];
    }
    g_net_ench.xp_seed = g_net.window_props[3];
}

static int net_ench_lapis(void) {
    const ItemStack *l = net_window_slot(g_net.window_id, 1);
    return l && !stack_empty(l) ? l->count : 0;
}

static void enchant_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    net_ench_sync();
    ench_view_draw_bg(&g_net_ench, cs, g, mx, my, partial, net_ench_lapis());
}

static void enchant_fg_net(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    cs_draw_label(ext(cs)->name, 12, 5);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static void enchant_screen_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    cs_draw(s, g, mx, my, partial);
    net_ench_sync();
    ench_view_draw_tooltip(&g_net_ench, cs, g, mx, my, net_ench_lapis());
}

static int net_win_tick(ContainerScreen *cs, Game *g);

static int enchant_net_tick(ContainerScreen *cs, Game *g) {
    if (net_win_tick(cs, g)) return 1;
    net_ench_sync();
    ench_view_tick(&g_net_ench, net_window_slot(g_net.window_id, 0));
    return 0;
}

/* GuiEnchantment.mouseClicked: the slots first, then an offer the container's enchantItem allows is sent
 * (CPacketEnchantItem) */
static void enchant_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    int window = ext(cs)->window_id;
    cs_mouse_down(s, g, mx, my, button);
    if (!s->data || g->screen != s) return;
    int row = ench_view_row_at(cs, mx, my);
    net_ench_sync();
    if (row >= 0 && ench_view_can_enchant(&g_net_ench, g->player, net_window_slot(window, 0), net_window_slot(window, 1), row))
        net_send_enchant_item(window, row);
}

/* ---- anvil ------------------------------------------------------------------------------------------- */
/* ContainerRepair lives on both sides in vanilla, and has to here as well: EntityPlayerMP.sendSlotContents drops
 * the SPacketSetSlot for every slot while the server is answering a click (isChangingQuantityOnly), so the output
 * stack never arrives over the wire.  A vanilla client computes it itself from the two inputs, and so does this
 * one - the same updateRepairOutput the single-player screen and the server run (gui_enchant.c). */
typedef struct { TextField name; } AnvilState;
static AnvilState g_anvil;
static AnvilLogic g_net_anvil;

static void net_anvil_recompute(Container *c) {
    Player *p = c->g ? c->g->player : NULL;
    ItemStack out = anvil_update_output(&g_net_anvil, c->slots[0].st, c->slots[1].st, p && p->is_creative);
    st_set(c->slots[2].st, out);
}

static void net_anvil_changed(Container *c, int i) {
    if (i == 0 || i == 1) net_anvil_recompute(c);
}

static int net_anvil_can_take(Container *c, int i) {
    if (i != 2) return 1;
    Player *p = c->g ? c->g->player : NULL;
    return p && (p->is_creative || p->xp_level >= g_net_anvil.maximum_cost) && g_net_anvil.maximum_cost > 0 &&
           !stack_empty(c->slots[2].st);
}

/* ContainerRepair.transferStackInSlot (0 left, 1 right, 2 output, 3..38 player) */
static ItemStack transfer_anvil_net(Container *c, int n) {
    ItemStack none = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return none;
    ItemStack ret = stack_copy(s);
    int ok = 1;
    if (n == 2) ok = container_merge(c, s, 3, 39, 1);
    else if (n == 0 || n == 1) ok = container_merge(c, s, 3, 39, 0);
    else if (n >= 3 && n < 39) ok = container_merge(c, s, 0, 2, 0);
    if (!ok) { stack_free(&ret); return none; }
    if (stack_empty(s)) slot_put(c, n, stack_make(0, 0, 0));
    else { c->dirty = 1; if (c->changed) c->changed(c, n); }
    if (!stack_empty(s) && s->count == ret.count) { stack_free(&ret); return none; }
    if (c->on_take) c->on_take(c, n, s);
    return ret;
}

/* the output slot's onTake, without the half of it World.isRemote guards (the anvil's own damage) */
static void net_anvil_on_take(Container *c, int i, ItemStack *taken) {
    (void)taken;
    if (i != 2) return;
    Player *p = c->g ? c->g->player : NULL;
    if (p && !p->is_creative) player_remove_levels(p, g_net_anvil.maximum_cost);
    slot_put(c, 0, stack_make(0, 0, 0));
    if (g_net_anvil.material_cost > 0 && !stack_empty(c->slots[1].st) &&
        c->slots[1].st->count > g_net_anvil.material_cost) {
        c->slots[1].st->count -= g_net_anvil.material_cost;
        c->dirty = 1;
    } else {
        slot_put(c, 1, stack_make(0, 0, 0));
    }
    g_net_anvil.maximum_cost = 0;
}

static void anvil_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    int w = g_net.window_id;
    anvil_view_draw_bg(cs, net_window_slot(w, 0), net_window_slot(w, 1), net_window_slot(w, 2));
}

/* the cost is ContainerRepair.maximumCost: computed on this side as the inputs change, and window property 0 */
static void anvil_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)mx; (void)my;
    anvil_view_draw_fg(cs, g, g_net.window_props[0], net_window_slot(g_net.window_id, 2), net_anvil_can_take(&cs->c, 2));
}

/* GuiRepair.sendSlotContents(slot 0): the field takes the new item's name (and is enabled only with an item), which
 * renameItem then sends */
static ItemStack g_anvil_last_left;

int stack_tags_equal(const ItemStack *a, const ItemStack *b);       /* item.c */

static int anvil_stacks_equal(const ItemStack *a, const ItemStack *b) {   /* ItemStack.areItemStacksEqual */
    if (stack_empty(a) && stack_empty(b)) return 1;
    if (stack_empty(a) || stack_empty(b)) return 0;
    return a->count == b->count && a->id == b->id && a->damage == b->damage && stack_tags_equal(a, b);
}

static void net_anvil_rename(ContainerScreen *cs) {   /* GuiRepair.renameItem */
    const ItemStack *left = net_window_slot(g_net.window_id, 0);
    char text[256];
    snprintf(text, sizeof text, "%s", g_anvil.name.text);
    if (left && !stack_empty(left) && !(left->tag && nbt_get(left->tag, "display") && nbt_get(nbt_get(left->tag, "display"), "Name"))) {
        char disp[256];
        gui_item_display_name(left, disp, sizeof disp);
        if (!strcmp(text, disp)) text[0] = 0;
    }
    anvil_set_item_name(&g_net_anvil, cs->c.slots[2].st, text);
    net_anvil_recompute(&cs->c);
    net_send_item_name(text);
}

static int anvil_net_tick(ContainerScreen *cs, Game *g) {
    if (net_win_tick(cs, g)) return 1;
    textfield_tick(&g_anvil.name);
    const ItemStack *left = net_window_slot(g_net.window_id, 0);
    if (left && !anvil_stacks_equal(left, &g_anvil_last_left)) {
        stack_free(&g_anvil_last_left);
        g_anvil_last_left = stack_copy(left);
        if (stack_empty(left)) {
            textfield_set(&g_anvil.name, "");
            g_anvil.name.enabled = 0;
        } else {
            char disp[256];
            gui_item_display_name(left, disp, sizeof disp);
            textfield_set(&g_anvil.name, disp);
            g_anvil.name.line_scroll = 0;
            g_anvil.name.enabled = 1;
            net_anvil_rename(cs);
        }
    }
    return 0;
}

static void anvil_layout(ContainerScreen *cs, Game *g) {   /* GuiRepair.initGui */
    (void)g;
    char keep[160];   /* 35 UTF-16 units: at most 140 bytes of UTF-8 */
    utf8_copy(keep, sizeof keep, g_anvil.name.text);
    int enabled = g_anvil.name.enabled;
    textfield_init(&g_anvil.name, cs->left + 62, cs->top + 24, 103, 12, 35);
    g_anvil.name.bordered = 0;
    g_anvil.name.focused = 1;
    g_anvil.name.enabled = enabled;
    textfield_set(&g_anvil.name, keep);
}

static void anvil_key(Screen *s, Game *g, int key, uint32_t chr) {
    ContainerScreen *cs = s->data;
    if (key != KEY_ESCAPE && textfield_key(&g_anvil.name, key, chr)) {
        net_anvil_rename(cs);   /* renameItem: ContainerRepair.updateItemName here too, and MC|ItemName */
        return;
    }
    cs_key(s, g, key, chr);
}

/* GuiRepair.mouseClicked: super.mouseClicked (GuiContainer's: the loop, the slots), then nameField.mouseClicked -
 * [forgegui5] in that order */
static void anvil_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    cs_mouse_down(s, g, mx, my, button);
    textfield_click(&g_anvil.name, mx, my, button);
}

static void anvil_draw(Screen *s, Game *g, int mx, int my, float partial) {
    cs_draw(s, g, mx, my, partial);
    glDisable(GL_DEPTH_TEST);
    anvil_view_draw_field(&g_anvil.name);
}

/* ---- beacon (GuiBeacon over ContainerLocalMenu: the window properties are the tile's fields) -------------------
 * The fields default to 0 until the server's window properties arrive, so the power buttons are made at the first
 * updateScreen, as on vanilla's client; choosing a power sets the local field (setField) and rebuilds the buttons;
 * Done sends MC|Beacon with both fields and closes the window, Cancel only closes it. */
static BeaconView g_net_beacon;

static int net_beacon_has_payment(void) { return !stack_empty(net_window_slot(g_net.window_id, 0)); }

static void net_beacon_sync_fields(void) {   /* the view reads ContainerLocalMenu.getField */
    g_net_beacon.levels = g_net.window_props[0];
    g_net_beacon.primary = g_net.window_props[1];
    g_net_beacon.secondary = g_net.window_props[2];
}

static void beacon_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)partial;
    beacon_view_draw_bg(&g_net_beacon, cs, mx, my);
}

/* drawGuiContainerForegroundLayer: the two titles and the hovered button's tooltip */
static void beacon_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    beacon_view_draw_fg(&g_net_beacon, cs, g, mx, my);
}

static int net_win_tick(ContainerScreen *cs, Game *g);

/* GuiBeacon.initGui after GuiContainer's: the confirm and cancel buttons; the powers wait for updateScreen */
static void beacon_layout(ContainerScreen *cs, Game *g) {
    (void)g;
    beacon_view_init(&g_net_beacon, cs->left, cs->top);
}

static int beacon_net_tick(ContainerScreen *cs, Game *g) {
    if (net_win_tick(cs, g)) return 1;
    net_beacon_sync_fields();
    beacon_view_tick(&g_net_beacon, net_beacon_has_payment());
    return 0;
}

/* GuiScreen.mouseClicked over the buttons (an enabled one clicks, then actionPerformed), then GuiContainer's slots */
/* GuiBeacon.actionPerformed's part past the buttons: a power chosen (tileBeacon.setField), confirm and cancel */
static void beacon_acted(Screen *s, Game *g, int r) {
    if (r == BEACON_BTN_POWER) {   /* tileBeacon.setField */
        g_net.window_props[1] = g_net_beacon.primary;
        g_net.window_props[2] = g_net_beacon.secondary;
        return;
    }
    if (r == BEACON_BTN_CONFIRM) net_send_beacon(g_net_beacon.primary, g_net_beacon.secondary);
    if (r == BEACON_BTN_CONFIRM || r == BEACON_BTN_CANCEL) game_display_screen(g, NULL);   /* CPacketCloseWindow */
}

/* GuiBeacon has GuiContainer's mouseClicked: the loop over buttonList, then - [forgegui5] whatever it did - the slot
 * code (cs_mouse_down; not over the window confirm / cancel closed) */
static void beacon_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    if (button == 0) {
        net_beacon_sync_fields();
        beacon_view_click(&g_net_beacon, mx, my, net_beacon_has_payment(), beacon_acted);
    }
    cs_mouse_down(s, g, mx, my, button);
}

/* ---- horse (GuiScreenHorseInventory over the client's ContainerHorseInventory) ---------------------------------
 * As on vanilla's client the horse entity of the client world decides the slots: the saddle slot is enabled for a
 * horse that can be saddled and takes one saddle, the armour slot for one that wears armour (horse armour, or a
 * llama's carpet; one item), and a chested donkey, mule or llama shows its columns of chest slots; the screen draws
 * those slots' backgrounds and the animal turning to follow the mouse. */
enum { NHF_SADDLE = 1, NHF_ARMOR = 2, NHF_LLAMA = 4 };
static struct { int entity_id, flags, columns, size; } g_net_horse;

static Entity *net_horse_entity(Game *g) {
    Entity *e = g->world ? world_entity_by_id(g->world, g_net_horse.entity_id) : NULL;
    return e && !e->isDead ? e : NULL;
}

/* ContainerHorseInventory's two slot overrides: isItemValid (and getSlotStackLimit 1 for the armour) */
static int net_horse_valid(Container *c, int i, const ItemStack *st) {
    if (c->slots[i].inv != INV_TILE) return 1;
    int idx = c->slots[i].index, f = g_net_horse.flags;
    if (idx == 0) return !stack_empty(st) && st->id == 329 && stack_empty(c->slots[i].st) && (f & NHF_SADDLE);
    if (idx == 1) {
        if (stack_empty(st) || !(f & NHF_ARMOR)) return 0;
        return (f & NHF_LLAMA) ? st->id == 171 : st->id >= 417 && st->id <= 419;   /* carpet / HorseArmorType */
    }
    return 1;
}

static int net_horse_limit(Container *c, int i) { return c->slots[i].inv == INV_TILE && c->slots[i].index == 1 ? 1 : 64; }

/* ContainerHorseInventory.transferStackInSlot */
static ItemStack transfer_horse_net(Container *c, int n) {
    int size = g_net_horse.size;
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int fail;
    if (n < size) fail = !container_merge(c, s2, size, c->count, 1);
    else if (slot_is_valid(c, 1, s2) && stack_empty(c->slots[1].st)) fail = !container_merge(c, s2, 1, 2, 0);
    else if (slot_is_valid(c, 0, s2)) fail = !container_merge(c, s2, 0, 1, 0);
    else fail = size <= 2 || !container_merge(c, s2, 2, size, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s2);
    c->dirty = 1;
    return ret;
}

static void horse_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)partial;
    tex_bind("textures/gui/container/horse.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    if (g_net_horse.columns > 0) gui_draw_tex(cs->left + 79, cs->top + 17, 0, cs->ysize, g_net_horse.columns * 18, 54);
    if (g_net_horse.flags & NHF_SADDLE) gui_draw_tex(cs->left + 7, cs->top + 35 - 18, 18, cs->ysize + 54, 18, 18);
    if (g_net_horse.flags & NHF_ARMOR)
        gui_draw_tex(cs->left + 7, cs->top + 35, (g_net_horse.flags & NHF_LLAMA) ? 36 : 0, cs->ysize + 54, 18, 18);
    Entity *e = net_horse_entity(g);
    if (e) draw_entity_on_screen(g, e, cs->left + 51, cs->top + 60, 17, (float)(cs->left + 51) - (float)mx, (float)(cs->top + 75 - 50) - (float)my);
}

/* ---- merchant (GuiMerchant, driven by MC|TrList / MC|TrSel) ------------------------------------------ */
/* [entities] NpcMerchant: the client's stand-in merchant holds the MC|TrList recipes (g_net.trades). As on the vanilla
 * client, InventoryMerchant recomputes the result slot from them whenever a payment slot changes or a trade is
 * selected, SlotMerchantResult.onTake pays from the payment slots and NpcMerchant.useRecipe counts the use (a used-up
 * trade shows its X until the server sends a new list); the server's slot updates still overwrite all three slots. */

int nbt_equal(const Nbt *a, const Nbt *b);   /* item.c */

/* NBTUtil.areNBTEquals(a, b, false): every tag of a is present (recursively) in b; list elements in any order */
static int merchant_nbt_contained(const Nbt *a, const Nbt *b) {
    if (a == b || !a) return 1;
    if (!b || a->type != b->type) return 0;
    if (a->type == TAG_COMPOUND) {
        for (int i = 0; i < a->count; i++) {
            const Nbt *ca = a->children[i];
            if (!ca->name || !merchant_nbt_contained(ca, nbt_get(b, ca->name))) return 0;
        }
        return 1;
    }
    if (a->type == TAG_LIST) {
        if (a->count == 0) return b->count == 0;
        for (int i = 0; i < a->count; i++) {
            int found = 0;
            for (int j = 0; j < b->count && !found; j++) found = merchant_nbt_contained(a->children[i], b->children[j]);
            if (!found) return 0;
        }
        return 1;
    }
    return nbt_equal(a, b);
}

/* MerchantRecipeList.areItemStacksExactlyEqual(input, recipe) */
static int merchant_exactly_equal(const ItemStack *in, const ItemStack *recipe) {
    int ein = stack_empty(in), er = stack_empty(recipe);
    if (ein || er) return ein && er;
    if (in->id != recipe->id || in->damage != recipe->damage) return 0;
    return !recipe->tag || (in->tag && merchant_nbt_contained(recipe->tag, in->tag));
}

/* MerchantRecipe.isRecipeDisabled (a list entry flagged disabled arrives with its uses compensated to the maximum) */
static int trade_disabled(const NetTrade *t) { return t->disabled || t->uses >= t->max_uses; }

/* MerchantRecipeList.canRecipeBeUsed: the selected recipe only, or (index 0 / out of range) the first that fits */
static int merchant_can_use(const ItemStack *a, const ItemStack *b, int n) {
    int count = g_net.trade_count;
    if (n > 0 && n < count) {
        const NetTrade *r = &g_net.trades[n];
        int second = !stack_empty(&r->buy2);
        if (merchant_exactly_equal(a, &r->buy) && ((stack_empty(b) && !second) || (second && merchant_exactly_equal(b, &r->buy2))) &&
            a->count >= r->buy.count && (!second || b->count >= r->buy2.count))
            return n;
        return -1;
    }
    for (int i = 0; i < count; i++) {
        const NetTrade *r = &g_net.trades[i];
        int second = !stack_empty(&r->buy2);
        if (!merchant_exactly_equal(a, &r->buy) || a->count < r->buy.count) continue;
        if ((second || !stack_empty(b)) && (!second || !merchant_exactly_equal(b, &r->buy2) || b->count < r->buy2.count)) continue;
        return i;
    }
    return -1;
}

/* InventoryMerchant.resetRecipeAndSlots on the window's three slots (NpcMerchant.verifySellingItem does nothing) */
static void merchant_reset(Container *c) {
    NetWinExt *x = c->owner;
    if (x->resetting || c->count < 3) return;
    x->resetting = 1;
    x->current_recipe = -1;
    ItemStack empty = stack_make(0, 0, 0);
    const ItemStack *a = c->slots[0].st, *b = c->slots[1].st;
    ItemStack *out = c->slots[2].st;
    if (stack_empty(a)) { a = b; b = &empty; }
    int r = -1;
    if (!stack_empty(a)) {
        r = merchant_can_use(a, b, x->recipe_index);
        if (r >= 0 && trade_disabled(&g_net.trades[r])) r = -1;
        if (r < 0 && !stack_empty(b)) {
            r = merchant_can_use(b, a, x->recipe_index);
            if (r >= 0 && trade_disabled(&g_net.trades[r])) r = -1;
        }
    }
    st_set(out, r >= 0 ? stack_copy(&g_net.trades[r].sell) : stack_make(0, 0, 0));
    x->current_recipe = r;
    x->resetting = 0;
}

static void merchant_changed(Container *c, int i) {
    if (i == 0 || i == 1) merchant_reset(c);   /* InventoryMerchant.inventoryResetNeededOnSlotChange */
}

/* SlotMerchantResult.doTrade */
static int merchant_do_trade(const NetTrade *r, ItemStack *a, ItemStack *b) {
    if (stack_empty(a) || a->id != r->buy.id || a->count < r->buy.count) return 0;
    if (!stack_empty(&r->buy2) && !stack_empty(b) && r->buy2.id == b->id && b->count >= r->buy2.count) {
        a->count -= r->buy.count;
        b->count -= r->buy2.count;
        st_normalize(a);
        st_normalize(b);
        return 1;
    }
    if (stack_empty(&r->buy2) && stack_empty(b)) {
        a->count -= r->buy.count;
        st_normalize(a);
        return 1;
    }
    return 0;
}

/* SlotMerchantResult.onTake: pay, NpcMerchant.useRecipe (incrementToolUses), then reset the slots */
static void merchant_on_take(Container *c, int i, ItemStack *taken) {
    (void)taken;
    NetWinExt *x = c->owner;
    if (i != 2 || c->count < 3) return;
    int r = x->current_recipe;
    if (r < 0 || r >= g_net.trade_count) return;
    NetTrade *t = &g_net.trades[r];
    if (merchant_do_trade(t, c->slots[0].st, c->slots[1].st) || merchant_do_trade(t, c->slots[1].st, c->slots[0].st)) {
        t->uses++;
        merchant_reset(c);
    }
}

/* ContainerMerchant.transferStackInSlot (result to the inventory from the back, payment to the inventory, inventory
 * between main and hotbar) */
static ItemStack merchant_transfer(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int fail;
    if (n == 2) fail = !container_merge(c, s2, 3, 39, 1);
    else if (n == 0 || n == 1) fail = !container_merge(c, s2, 3, 39, 0);
    else if (n >= 3 && n < 30) fail = !container_merge(c, s2, 30, 39, 0);
    else fail = n >= 30 && n < 39 && !container_merge(c, s2, 3, 30, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s2);
    c->dirty = 1;
    if (c->changed) c->changed(c, n);
    if (s2->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (c->on_take) c->on_take(c, n, s2);
    return ret;
}

static void merchant_layout(ContainerScreen *cs, Game *g) {
    (void)g;
    NetWinExt *x = ext(cs);
    button_init(&x->next, 1, cs->left + 120 + 27, cs->top + 24 - 1, 12, 19, "");
    button_init(&x->prev, 2, cs->left + 36 - 19, cs->top + 24 - 1, 12, 19, "");
    screen_button_ref(&x->next);   /* [forgegui4] "this.addButton(new MerchantButton(...))": the buttonList */
    screen_button_ref(&x->prev);
}

/* GuiMerchant.MerchantButton.drawButton: u 176 (+ width hovered, + 2 * width disabled), v 0 / height for back */
static void merchant_arrow(Button *b, int forward, int mx, int my) {
    if (!b->visible) return;
    tex_bind("textures/gui/container/villager.png");
    glColor4f(1, 1, 1, 1);
    int hovered = mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
    int u = 176, v = forward ? 0 : b->h;
    if (!b->enabled) u += b->w * 2;
    else if (hovered) u += b->w;
    gui_draw_tex(b->x, b->y, u, v, b->w, b->h);
}

/* GuiMerchant.drawGuiContainerBackgroundLayer (+ its buttons, drawn by GuiScreen.drawScreen) */
static void merchant_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)partial;
    NetWinExt *x = ext(cs);
    tex_bind("textures/gui/container/villager.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    int count = g_net.trade_count;
    if (count > 0 && x->selected >= 0 && x->selected < count && trade_disabled(&g_net.trades[x->selected])) {
        gui_draw_tex(cs->left + 83, cs->top + 21, 212, 0, 28, 21);
        gui_draw_tex(cs->left + 83, cs->top + 51, 212, 0, 28, 21);
    }
    x->next.visible = x->prev.visible = 1;
    merchant_arrow(&x->next, 1, mx, my);
    merchant_arrow(&x->prev, 0, mx, my);
}

static void merchant_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    const char *n = ext(cs)->name;
    cs_draw_label(n, cs->xsize / 2 - font_width(n) / 2, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

/* GuiMerchant.drawScreen: the selected trade's items with their tooltips, the "merchant.deprecated" hint */
static void merchant_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    NetWinExt *x = ext(cs);
    gui_draw_default_background(g);
    cs_draw_container(cs, g, mx, my, partial);
    int count = g_net.trade_count;
    if (count > 0 && x->selected >= 0 && x->selected < count) {
        const NetTrade *r = &g_net.trades[x->selected];
        gui_draw_item_with_text(&r->buy, cs->left + 36, cs->top + 24, NULL);
        if (!stack_empty(&r->buy2)) gui_draw_item_with_text(&r->buy2, cs->left + 62, cs->top + 24, NULL);
        gui_draw_item_with_text(&r->sell, cs->left + 120, cs->top + 24, NULL);
        glDisable(GL_DEPTH_TEST);
        glColor4f(1, 1, 1, 1);
        if (cs_point_in_region(cs, 36, 24, 16, 16, mx, my) && !stack_empty(&r->buy)) {
            gui_draw_item_tooltip(g, &r->buy, mx, my);
        } else if (!stack_empty(&r->buy2) && cs_point_in_region(cs, 62, 24, 16, 16, mx, my)) {
            gui_draw_item_tooltip(g, &r->buy2, mx, my);
        } else if (!stack_empty(&r->sell) && cs_point_in_region(cs, 120, 24, 16, 16, mx, my)) {
            gui_draw_item_tooltip(g, &r->sell, mx, my);
        } else if (trade_disabled(r) && (cs_point_in_region(cs, 83, 21, 28, 21, mx, my) || cs_point_in_region(cs, 83, 51, 28, 21, mx, my))) {
            const char *line = i18n("merchant.deprecated");
            gui_draw_tooltip(g, &line, 1, mx, my);
        }
    }
    cs_render_hovered_tooltip(cs, g, mx, my);
}

/* GuiMerchant.actionPerformed: move the selection (clamped), ContainerMerchant.setCurrentRecipeIndex, MC|TrSel */
static void merchant_select(ContainerScreen *cs, int index) {
    NetWinExt *x = ext(cs);
    if (index >= g_net.trade_count) index = g_net.trade_count - 1;
    if (index < 0) index = 0;
    x->selected = index;
    x->recipe_index = index;
    merchant_reset(&cs->c);
    net_send_trade_select(index);
}

/* GuiMerchant.actionPerformed compares the button it gets with its own two, so a mod's does nothing here */
static void merchant_action(Screen *s, Game *g, Button *act) {
    ContainerScreen *cs = s->data;
    NetWinExt *x = ext(cs);
    if (act == &x->next) merchant_select(cs, x->selected + 1);
    else if (act == &x->prev) merchant_select(cs, x->selected - 1);
}

static void merchant_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    NetWinExt *x = ext(cs);
    /* [forgegui4] mouseClicked's loop: its next and previous buttons (ActionPerformedEvent), then the mods'
     * (game.c screen_buttons_click); one on its own buttons ends the press */
    Button *own[2] = {&x->next, &x->prev};
    /* [forgegui5] then GuiContainer's slot code (cs_mouse_down), a trade button pressed or not */
    if (button == 0 && screen_buttons_click(own, 2, mx, my, merchant_action) == 2) return;
    cs_mouse_down(s, g, mx, my, button);
}

/* GuiMerchant.updateScreen: the buttons follow the list (NpcMerchant.setRecipes replaces it) */
static int merchant_tick(ContainerScreen *cs, Game *g) {
    NetWinExt *x = ext(cs);
    if (net_win_tick(cs, g)) return 1;
    if (x->serial != g_net.trade_serial) x->serial = g_net.trade_serial;
    x->next.enabled = x->selected < g_net.trade_count - 1;
    x->prev.enabled = x->selected > 0;
    return 0;
}

static void cs_wheel_noop(Screen *s, Game *g, int delta) { (void)s; (void)g; (void)delta; }

static const ScreenClass MERCHANT_CLASS = {
    "GuiMerchant", cs_init, merchant_draw, cs_tick, cs_key, merchant_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0, cs_closed};
static const ScreenClass ENCHANT_CLASS = {
    "GuiEnchantment", cs_init, enchant_screen_draw, cs_tick, cs_key, enchant_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0, cs_closed};
static const ScreenClass ANVIL_CLASS = {
    "GuiRepair", cs_init, anvil_draw, cs_tick, anvil_key, anvil_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0, cs_closed};
static const ScreenClass BEACON_CLASS = {
    "GuiBeacon", cs_init, cs_draw, cs_tick, cs_key, beacon_mouse_down, cs_mouse_up, cs_mouse_drag,
    cs_wheel_noop, cs_close, 0, cs_closed};

/* ---- the factory -------------------------------------------------------------------------------------- */
static void add_server_slots(Container *c, int n, const int *xy) {
    for (int i = 0; i < n; i++) {
        ItemStack *st = net_window_slot(g_net.window_id, i);
        if (!st) break;
        container_add(c, st, INV_TILE, i, xy[i * 2], xy[i * 2 + 1], SK_NORMAL);
    }
}

/* the window's slots with their Slot subclasses, so the client refuses what vanilla's client refuses */
static void add_server_slots_kinds(Container *c, int n, const int *xy, const int *kinds) {
    NetWinExt *x = c->owner;
    for (int i = 0; i < n; i++) {
        ItemStack *st = x && x->local ? &x->local[i] : net_window_slot(g_net.window_id, i);
        if (!st) break;
        container_add(c, st, INV_TILE, i, xy[i * 2], xy[i * 2 + 1], kinds[i]);
    }
}

static ItemStack transfer_dispenser_net(Container *c, int n) { return transfer_tile_then_player(c, n, 9, 1); }   /* ContainerDispenser */

static Screen *build_window_local(Game *g, int window_id, const char *type, const char *title, int slots, int local);
static Screen *build_window(Game *g, int window_id, const char *type, const char *title, int slots) {
    return build_window_local(g, window_id, type, title, slots, 0);
}

/* r4: GuiCrafting over a ContainerWorkbench a mod made on the client (Minecraft.displayGuiScreen(new GuiCrafting(...))
 * with no server window): the crafting table screen with its recipe book, as vanilla's GuiCrafting is the same class
 * whoever made its container, over a grid and result of the client's own; clicks and the book's recipe placements
 * go to the server under the container's window id (0 unless the mod set one), as vanilla's client sends them */
Screen *net_gui_local_window(Game *g, int window_id, const char *type, const char *title) {
    return build_window_local(g, window_id, type, title, 0, 1);
}

static Screen *build_window_local(Game *g, int window_id, const char *type, const char *title, int slots, int local) {
    if (!g->player || !net_in_play()) return NULL;
    int t = window_type_of(type);
    if (t == NW_UNKNOWN || (local && t != NW_CRAFTING)) return NULL;
    ContainerScreen *cs = container_screen_alloc(t);
    NetWinExt *x = xcalloc(1, sizeof *x);
    cs->ext = x;
    if (local) x->local = xcalloc(NET_MAX_WINDOW_SLOTS, sizeof *x->local);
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
        int kinds[54];
        for (int i = 0; i < rows * 9; i++) {
            coords[i * 2] = 8 + (i % 9) * 18;
            coords[i * 2 + 1] = 18 + (i / 9) * 18;
            kinds[i] = t == NW_SHULKER ? SK_SHULKER : SK_NORMAL;   /* SlotShulkerBox */
        }
        add_server_slots_kinds(c, rows * 9, coords, kinds);
        container_add_player_inventory(c, g->player, 8, 103 + (rows - 4) * 18);
        cs->draw_bg = t == NW_CHEST ? chest_bg : bg_simple;
        cs->texture = "textures/gui/container/shulker_box.png";
        cs->draw_fg = fg_left;
        c->transfer = transfer_generic;
        break;
    }
    case NW_CRAFTING: {
        static const int XY[10 * 2] = {124, 35, 30, 17, 48, 17, 66, 17, 30, 35, 48, 35, 66, 35, 30, 53, 48, 53, 66, 53};
        static const int KINDS[10] = {SK_CRAFT_RESULT};   /* SlotCrafting, then the grid */
        x->container_slots = 10;
        add_server_slots_kinds(c, 10, XY, KINDS);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/crafting_table.png";
        cs->draw_bg = craft_bg;
        cs->draw_fg = craft_fg;
        recipe_book_free(g_craft_book);
        craft_book_sync(cs);
        g_craft_book = recipe_book_create(&g_craft_view);
        cs->layout = craft_layout;
        cs->pre_click = craft_pre_click;
        cs->pre_key = craft_pre_key;
        cs->handle_click = craft_handle_click;
        break;
    }
    case NW_FURNACE: {
        static const int XY[3 * 2] = {56, 17, 56, 53, 116, 35};
        static const int KINDS[3] = {SK_NORMAL, SK_FURNACE_FUEL, SK_FURNACE_OUT};
        x->container_slots = 3;
        add_server_slots_kinds(c, 3, XY, KINDS);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/furnace.png";
        cs->draw_bg = furnace_bg;
        c->transfer = gui_transfer_furnace;
        break;
    }
    case NW_DISPENSER: {
        x->container_slots = 9;
        for (int i = 0; i < 9; i++) { coords[i * 2] = 62 + (i % 3) * 18; coords[i * 2 + 1] = 17 + (i / 3) * 18; }
        add_server_slots(c, 9, coords);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/dispenser.png";
        c->transfer = transfer_dispenser_net;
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
        static const int KINDS[5] = {SK_POTION, SK_POTION, SK_POTION, SK_BREW_INGREDIENT, SK_BREW_FUEL};
        x->container_slots = 5;
        add_server_slots_kinds(c, 5, XY, KINDS);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/brewing_stand.png";
        cs->draw_bg = brewing_bg;
        c->transfer = gui_transfer_brewing;
        break;
    }
    case NW_ENCHANT: {
        x->container_slots = 2;
        /* ContainerEnchantment's two slots: any item, one at a time; lapis lazuli only */
        container_add(c, net_window_slot(g_net.window_id, 0), INV_TILE, 0, 15, 47, SK_ENCHANT_ITEM);
        container_add(c, net_window_slot(g_net.window_id, 1), INV_TILE, 1, 35, 47, SK_ENCHANT_LAPIS);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/enchanting_table.png";
        cs->draw_bg = enchant_bg;
        cs->draw_fg = enchant_fg_net;
        cs->on_tick = enchant_net_tick;
        c->transfer = ench_transfer_stack;
        ench_view_free(&g_net_ench);
        ench_view_init(&g_net_ench);
        cls = &ENCHANT_CLASS;
        break;
    }
    case NW_ANVIL: {
        static const int XY[3 * 2] = {27, 47, 76, 47, 134, 47};
        static const int KINDS[3] = {SK_NORMAL, SK_NORMAL, SK_OUTPUT};
        x->container_slots = 3;
        add_server_slots_kinds(c, 3, XY, KINDS);
        container_add_player_inventory(c, g->player, 8, 84);
        cs->texture = "textures/gui/container/anvil.png";
        cs->draw_bg = anvil_bg;
        cs->draw_fg = anvil_fg;
        cs->layout = anvil_layout;
        cs->on_tick = anvil_net_tick;
        memset(&g_net_anvil, 0, sizeof g_net_anvil);
        textfield_set(&g_anvil.name, "");   /* a new GuiRepair: an empty, disabled field */
        g_anvil.name.enabled = 0;
        stack_free(&g_anvil_last_left);
        memset(&g_anvil_last_left, 0, sizeof g_anvil_last_left);
        c->changed = net_anvil_changed;
        c->on_take = net_anvil_on_take;
        c->custom_can_take = net_anvil_can_take;
        c->transfer = transfer_anvil_net;
        cls = &ANVIL_CLASS;
        break;
    }
    case NW_BEACON: {
        static const int XY[1 * 2] = {136, 110};
        static const int KINDS[1] = {SK_BEACON_PAYMENT};
        x->container_slots = 1;
        cs->xsize = 230;
        cs->ysize = 219;
        add_server_slots_kinds(c, 1, XY, KINDS);
        c->transfer = gui_transfer_beacon;
        container_add_player_inventory(c, g->player, 36, 137);
        cs->draw_bg = beacon_bg;
        cs->draw_fg = beacon_fg;
        cs->on_tick = beacon_net_tick;
        cs->layout = beacon_layout;
        net_beacon_sync_fields();
        g_net_beacon.nbtn = 0;
        cls = &BEACON_CLASS;
        break;
    }
    case NW_VILLAGER: {
        static const int XY[3 * 2] = {36, 53, 62, 53, 120, 53};
        x->container_slots = 3;
        x->current_recipe = -1;
        add_server_slots(c, 3, XY);
        if (c->count == 3) c->slots[2].kind = SK_OUTPUT;   /* [entities] SlotMerchantResult: nothing can be put in */
        container_add_player_inventory(c, g->player, 8, 84);
        c->changed = merchant_changed;      /* [entities] InventoryMerchant / SlotMerchantResult (NpcMerchant) */
        c->on_take = merchant_on_take;
        c->transfer = merchant_transfer;
        cs->draw_bg = merchant_bg;
        cs->draw_fg = merchant_fg;
        cs->layout = merchant_layout;
        cs->on_tick = merchant_tick;
        cls = &MERCHANT_CLASS;
        break;
    }
    case NW_HORSE: {
        int n = slots > 0 ? slots : 2;
        if (n > 2 + 3 * 5) n = 2 + 3 * 5;
        x->container_slots = n;
        g_net_horse.entity_id = g_net.window_entity_id;
        g_net_horse.size = n;
        int size = 0, cols = 0, flags = 0;
        Entity *he = net_horse_entity(g);
        if (he && horse_inventory(he, &size, &cols, &flags)) {
            g_net_horse.flags = flags;
            g_net_horse.columns = cols;
        } else {   /* (no such horse here: what the slot count implies) */
            g_net_horse.flags = NHF_SADDLE | NHF_ARMOR;
            g_net_horse.columns = (n - 2) / 3;
        }
        /* Slot.isEnabled == false: the slot stays (its index matters) but out of reach */
        for (int i = 0; i < n; i++) {
            ItemStack *st = net_window_slot(g_net.window_id, i);
            if (!st) break;
            if (i == 0) container_add(c, st, INV_TILE, 0, (g_net_horse.flags & NHF_SADDLE) ? 8 : -10000, 18, SK_CUSTOM);
            else if (i == 1) container_add(c, st, INV_TILE, 1, (g_net_horse.flags & NHF_ARMOR) ? 8 : -10000, 36, SK_CUSTOM);
            else {
                int k = i - 2, cc = g_net_horse.columns > 0 ? g_net_horse.columns : 5;
                int on = k < g_net_horse.columns * 3;
                container_add(c, st, INV_TILE, i, on ? 80 + (k % cc) * 18 : -10000, 18 + (k / cc) * 18, SK_NORMAL);
            }
        }
        container_add_player_inventory(c, g->player, 8, 84);
        c->custom_valid = net_horse_valid;
        c->custom_limit = net_horse_limit;
        cs->draw_bg = horse_bg;
        cs->draw_fg = fg_left;
        c->transfer = transfer_horse_net;
        break;
    }
    default: break;
    }
    return screen_new(cls ? cls : &CONTAINER_SCREEN_CLASS, cs);
}

static Screen *factory(Game *g, int window_id, const char *type, const char *title, int slots) {
    Screen *s = build_window(g, window_id, type, title, slots);
    if (!s) log_warn("net: unsupported container type '%s'", type);
    else log_info("net: opened container '%s' (%d slots, window %d)", type, slots, window_id);
    return s;
}

/* ================================================================== hooks installed on the connection */
static struct {
    char text[512];
    NetTextEvent events[16];
    int count;
} g_chat_events[64];
static int g_chat_event_head;

/* the click / hover styles of a chat line, keyed by its formatted text (server chat, and the single player messages
 * that carry a ClickEvent such as ScreenShotHelper's OPEN_FILE link) */
void chat_add_events(const char *formatted, const NetTextEvent *events, int count) {
    if (count <= 0) return;
    int i = g_chat_event_head++ % 64;
    snprintf(g_chat_events[i].text, sizeof g_chat_events[i].text, "%s", formatted);
    g_chat_events[i].count = count > 16 ? 16 : count;
    memcpy(g_chat_events[i].events, events, sizeof events[0] * (size_t)g_chat_events[i].count);
}

static void hook_chat_events(Game *g, int type, const char *formatted, const NetTextEvent *events, int count) {
    (void)g;
    if (type == 2) return;                               /* action bar lines are not clickable */
    chat_add_events(formatted, events, count);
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

/* NarratorChatListener.say: getUnformattedText of the message, or for player chat (a chat.type.text translation)
 * the same arguments in chat.type.text.narrate */
static void hook_narrate(Game *g, int type, const char *json) {
    (void)g;
    if (!g_options.narrator || !narrator_active() || !json) return;
    JVal *v = json_parse(json);
    char *text;
    if (v && v->type == J_OBJ && !strcmp(json_str(v, "translate", ""), "chat.type.text")) {
        JVal *with = json_get(v, "with");
        static const char HEAD[] = "{\"translate\":\"chat.type.text.narrate\",\"with\":";
        Buf b = {0};
        buf_push(&b, HEAD, sizeof HEAD - 1);
        char *args = with ? json_to_text(with) : NULL;
        buf_push(&b, args ? args : "[]", strlen(args ? args : "[]"));
        free(args);
        buf_push(&b, "}", 2);
        text = net_text_format_json((const char *)b.data);
        free(b.data);
    } else {
        text = net_text_format_json(json);
    }
    json_free(v);
    net_strip_formatting(text);
    narrator_chat(type, text);
    free(text);
}
static void hook_default_title_times(Game *g) { (void)g; hud_set_default_title_times(); }

/* SPacketChangeGameState 4 with value 0: GuiDownloadTerrain until the server's Respawn / position arrive */
static void hook_download_terrain(Game *g) { game_display_screen(g, screen_loading(i18n("multiplayer.downloadingTerrain"))); }

/* MC|BOpen -> EntityPlayerSP.openBook */
static void hook_open_book(Game *g, int hand) {
    if (g && g->player) book_open(g->player, hand, 0);
}

/* SPacketStatistics -> GuiStats.onStatsUpdated when the statistics screen is open */
static void hook_stats_updated(Game *g) { (void)g; stats_screen_updated(); }

/* SPacketPlaceGhostRecipe -> the open screen's GuiRecipeBook.setupGhostRecipe */
static void hook_place_ghost_recipe(Game *g, int recipe) { (void)g; recipe_book_server_ghost(recipe); }

/* NetHandlerPlayClient.handleChangeGameState(5): GuiScreenDemo, or one of its help lines into the chat with the
 * keys' current names */
static void hook_demo_event(Game *g, float value) {
    #define KN(k) key_display_name(g_options.keys[k].code)
    char a[32], b[32], c[32], d[32];
    snprintf(a, sizeof a, "%s", KN(KB_FORWARD));
    snprintf(b, sizeof b, "%s", KN(KB_LEFT));
    snprintf(c, sizeof c, "%s", KN(KB_BACK));
    snprintf(d, sizeof d, "%s", KN(KB_RIGHT));
    if (value == 0.0f) game_display_screen(g, screen_demo());
    else if (value == 101.0f) game_chat(g, "%s", i18n_fmt("demo.help.movement", a, b, c, d));
    else if (value == 102.0f) { snprintf(a, sizeof a, "%s", KN(KB_JUMP)); game_chat(g, "%s", i18n_fmt("demo.help.jump", a)); }
    else if (value == 103.0f) { snprintf(a, sizeof a, "%s", KN(KB_INVENTORY)); game_chat(g, "%s", i18n_fmt("demo.help.inventory", a)); }
    #undef KN
}

/* GameSettings.getKeyDisplayString for TextComponentKeybind */
static const char *keybind_display(const char *id) {
    for (int i = 0; i < g_options.key_count; i++)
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
    g_net_hooks.narrate = hook_narrate;
    g_net_hooks.default_title_times = hook_default_title_times;
    g_net_hooks.place_ghost_recipe = hook_place_ghost_recipe;
    g_net_hooks.demo_event = hook_demo_event;
    g_net_hooks.stats_updated = hook_stats_updated;
    g_chat_event_head = 0;
    memset(g_chat_events, 0, sizeof g_chat_events);
}

/* ================================================================== GuiPlayerTabOverlay */
/* (commands agent) renderPlayerlist port, shared by multiplayer and the single player scoreboard: in single player the
 * NetHandlerPlayClient player info map holds the local player only, and GuiIngame shows the list only while a "list"
 * objective is displayed. */
int gui_ingame_update_counter(void);   /* gui.c: GuiIngame.getUpdateCounter */

/* NetworkPlayerInfo's health animation state for drawScoreboardValues (per player name) */
typedef struct { char name[17]; int used; int last_health, display_health; int64_t last_health_time, blink_time; int64_t visibility_id; } TabHealth;
static TabHealth g_tab_health[128];
static int64_t g_tab_last_opened;     /* lastTimeOpened (updatePlayerList(true) after a hidden frame) */
static double g_tab_last_draw = -1.0;

static TabHealth *tab_health(const char *name) {
    TabHealth *free_slot = NULL;
    for (int i = 0; i < 128; i++) {
        if (g_tab_health[i].used && !strcmp(g_tab_health[i].name, name)) return &g_tab_health[i];
        if (!g_tab_health[i].used && !free_slot) free_slot = &g_tab_health[i];
    }
    if (!free_slot) free_slot = &g_tab_health[0];
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->used = 1;
    snprintf(free_slot->name, sizeof free_slot->name, "%s", name);
    return free_slot;
}

static const NetTeam *tab_team(const NetPlayerInfo *p) { return net_team_of(p->name); }

/* ENTRY_ORDERING: non-spectators first, then team name, then profile name */
static int cmp_players(const void *a, const void *b) {
    const NetPlayerInfo *pa = a, *pb = b;
    if ((pa->game_mode != 3) != (pb->game_mode != 3)) return pa->game_mode != 3 ? -1 : 1;
    const NetTeam *ta = tab_team(pa), *tb = tab_team(pb);
    int c = strcmp(ta ? ta->name : "", tb ? tb->name : "");
    if (c) return c;
    return strcmp(pa->name, pb->name);
}

/* drawPing(width, x, y): the bars sit at x + width - 11 */
static void draw_ping(int ping, int x, int y) {
    int bars = ping < 0 ? 5 : ping < 150 ? 0 : ping < 300 ? 1 : ping < 600 ? 2 : ping < 1000 ? 3 : 4;
    tex_bind(ICONS);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(x, y, 0, 176 + bars * 8, 10, 8);
}

/* getPlayerName: the list display name, else ScorePlayerTeam.formatPlayerName(team, name) */
static void tab_player_name(const NetPlayerInfo *p, char *out, size_t n) {
    if (p->display[0]) snprintf(out, n, "%s", p->display);
    else net_team_decorate(p->name, out, n);
}

static int tab_score(const NetObjective *o, const char *name) {
    int v = 0;
    if (!net_score_value(name, o->name, &v)) v = 0;   /* getOrCreateScore: a missing score is 0 */
    return v;
}

/* drawScoreboardValues */
static void draw_scoreboard_values(Game *g, const NetObjective *o, int y, const char *name, int x0, int x1) {
    int v = tab_score(o, name);
    if (o->render_type == 1) {
        TabHealth *h = tab_health(name);
        int64_t now = (int64_t)(plat_time() * 1000.0);
        int counter = gui_ingame_update_counter();
        tex_bind(ICONS);
        if (g_tab_last_opened == h->visibility_id) {
            if (v < h->last_health) { h->last_health_time = now; h->blink_time = counter + 20; }
            else if (v > h->last_health) { h->last_health_time = now; h->blink_time = counter + 10; }
        }
        if (now - h->last_health_time > 1000 || g_tab_last_opened != h->visibility_id) {
            h->last_health = v;
            h->display_health = v;
            h->last_health_time = now;
        }
        h->visibility_id = g_tab_last_opened;
        h->last_health = v;
        int hearts = (int)ceilf((float)(v > h->display_health ? v : h->display_health) / 2.0f);
        int a = (int)ceil((double)(v / 2)), b = (int)ceil((double)(h->display_health / 2));
        int slots = a > b ? a : b;
        if (slots < 10) slots = 10;
        int blink = h->blink_time > counter && (h->blink_time - counter) / 3 % 2 == 1;
        if (hearts > 0) {
            float f = (float)(x1 - x0 - 4) / (float)slots;
            if (f > 9.0f) f = 9.0f;
            if (f > 3.0f) {
                glColor4f(1, 1, 1, 1);
                for (int i = hearts; i < slots; i++) gui_draw_tex((int)((float)x0 + (float)i * f), y, blink ? 25 : 16, 0, 9, 9);
                for (int i = 0; i < hearts; i++) {
                    int hx = (int)((float)x0 + (float)i * f);
                    gui_draw_tex(hx, y, blink ? 25 : 16, 0, 9, 9);
                    if (blink) {
                        if (i * 2 + 1 < h->display_health) gui_draw_tex(hx, y, 70, 0, 9, 9);
                        if (i * 2 + 1 == h->display_health) gui_draw_tex(hx, y, 79, 0, 9, 9);
                    }
                    if (i * 2 + 1 < v) gui_draw_tex(hx, y, i >= 10 ? 160 : 52, 0, 9, 9);
                    if (i * 2 + 1 == v) gui_draw_tex(hx, y, i >= 10 ? 169 : 61, 0, 9, 9);
                }
            } else {
                float f2 = (float)v / 20.0f;
                if (f2 < 0.0f) f2 = 0.0f;
                if (f2 > 1.0f) f2 = 1.0f;
                uint32_t col = (uint32_t)((int)((1.0f - f2) * 255.0f) << 16 | (int)(f2 * 255.0f) << 8);
                char s[48], num[40];
                /* "" + (float)v / 2.0f: Float.toString of a half integer */
                snprintf(num, sizeof num, "%.1f", (double)((float)v / 2.0f));
                snprintf(s, sizeof s, "%s", num);
                if (x1 - font_width("hp") - font_width(s) >= x0) snprintf(s, sizeof s, "%shp", num);
                font_draw_shadow(s, (float)((x1 + x0) / 2 - font_width(s) / 2), (float)y, col | 0xFF000000u);
            }
        }
        (void)g;
    } else {
        char s[32];
        snprintf(s, sizeof s, "\xC2\xA7" "e%d", v);
        font_draw_shadow(s, (float)(x1 - font_width(s)), (float)y, 0xFFFFFFFFu);
    }
}

void net_tab_overlay_draw(Game *g) {
    if (g_options.hide_gui) return;
    NetPlayerInfo *list = xmalloc(sizeof(NetPlayerInfo) * 128);
    int n = 0, integrated = 0;
    const NetObjective *list_obj = net_display_objective(0);
    if (net_in_play()) {
        integrated = net_is_local();        /* Minecraft.isIntegratedServerRunning: single player, or its LAN host */
        n = g_net.player_count > 128 ? 128 : g_net.player_count;
        memcpy(list, g_net.players, sizeof list[0] * (size_t)n);
    } else if (g->world && g->player && !g->world->is_remote) {
        /* the integrated server's player list: the local player (ping 0) */
        integrated = 1;
        memset(&list[0], 0, sizeof list[0]);
        snprintf(list[0].name, sizeof list[0].name, "%s", sb_player_name());
        list[0].game_mode = g->player->game_type;
        n = 1;
    }
    /* GuiIngame: in single player the list only shows for more than one player or a "list" objective */
    if (n <= 0 || (integrated && n <= 1 && !list_obj)) { g_tab_last_draw = -1.0; free(list); return; }
    /* updatePlayerList(true): lastTimeOpened is taken when the list becomes visible */
    double now_s = plat_time();
    if (g_tab_last_draw < 0.0 || now_s - g_tab_last_draw > 0.25) g_tab_last_opened = (int64_t)(now_s * 1000.0);
    g_tab_last_draw = now_s;
    qsort(list, (size_t)n, sizeof list[0], cmp_players);

    int name_width = 0, score_width = 0;
    char (*labels)[256] = xmalloc(sizeof(*labels) * 128);
    for (int i = 0; i < n; i++) {
        tab_player_name(&list[i], labels[i], sizeof labels[i]);
        int w = font_width(labels[i]);
        if (w > name_width) name_width = w;
        if (!list_obj || list_obj->render_type == 1) continue;
        char sc[32];
        snprintf(sc, sizeof sc, " %d", tab_score(list_obj, list[i].name));
        w = font_width(sc);
        if (w > score_width) score_width = w;
    }
    if (n > 80) n = 80;
    int rows = n, columns = 1;
    while (rows > 20) {
        columns++;
        rows = (n + columns - 1) / columns;
    }
    int heads = integrated || g_net.conn.encrypted;
    int obj_width = list_obj ? (list_obj->render_type == 1 ? 90 : score_width) : 0;
    int sw = g->scaled_width;
    int cw = columns * ((heads ? 9 : 0) + name_width + obj_width + 13);
    if (cw > sw - 50) cw = sw - 50;
    int column_width = cw / columns;
    int left = sw / 2 - (column_width * columns + (columns - 1) * 5) / 2;
    int y = 10;
    int total = column_width * columns + (columns - 1) * 5;

    char header[1024], footer[1024];
    int header_lines = 0, footer_lines = 0;
    if (net_in_play() && g_net.tab_header[0]) header_lines = font_wrap(g_net.tab_header, sw - 50, header, sizeof header);
    if (net_in_play() && g_net.tab_footer[0]) footer_lines = font_wrap(g_net.tab_footer, sw - 50, footer, sizeof footer);
    for (int pass = 0; pass < 2; pass++) {
        const char *p = pass ? footer : header;
        for (int i = 0; i < (pass ? footer_lines : header_lines); i++) {
            char line[256];
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len >= sizeof line) len = sizeof line - 1;
            memcpy(line, p, len);
            line[len] = 0;
            if (font_width(line) > total) total = font_width(line);
            p = nl ? nl + 1 : p + len;
        }
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (header_lines > 0) {
        gui_draw_rect(sw / 2 - total / 2 - 1, y - 1, sw / 2 + total / 2 + 1, y + header_lines * 9, 0x80000000u);
        const char *p = header;
        for (int i = 0; i < header_lines; i++) {
            char line[256];
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len >= sizeof line) len = sizeof line - 1;
            memcpy(line, p, len);
            line[len] = 0;
            font_draw_shadow(line, (float)(sw / 2 - font_width(line) / 2), (float)y, 0xFFFFFFFFu);
            y += 9;
            p = nl ? nl + 1 : p + len;
        }
        y++;
    }
    gui_draw_rect(sw / 2 - total / 2 - 1, y - 1, sw / 2 + total / 2 + 1, y + rows * 9, 0x80000000u);
    for (int i = 0; i < n; i++) {
        int col = i / rows, row = i % rows;
        int x = left + col * column_width + col * 5;
        int ry = y + row * 9;
        glEnable(GL_BLEND);
        gui_draw_rect(x, ry, x + column_width, ry + 8, 0x20FFFFFFu);
        glColor4f(1, 1, 1, 1);
        if (heads) {
            /* the skin's face and (when worn) hat layer; Dinnerbone / Grumm wearing a cape are drawn upside down.
             * rendering (rnd): the entry's own skin (skins.c), and the cape / hat parts of whichever player entity
             * has the entry's UUID (World.getPlayerEntityByUUID), not only the local player's */
            Entity *pe = skins_player_by_uuid(g->world, list[i].uuid);
            int flip = pe && skins_wearing(pe, SKIN_PART_CAPE) &&
                       (!strcmp(list[i].name, "Dinnerbone") || !strcmp(list[i].name, "Grumm"));
            tex_bind(skins_for_uuid(list[i].uuid));
            gui_draw_tex_scaled(x, ry, 8.0f, (float)(8 + (flip ? 8 : 0)), 8, flip ? -8 : 8, 8, 8, 64.0f, 64.0f);
            if (pe && skins_wearing(pe, SKIN_PART_HAT))
                gui_draw_tex_scaled(x, ry, 40.0f, (float)(8 + (flip ? 8 : 0)), 8, flip ? -8 : 8, 8, 8, 64.0f, 64.0f);
            x += 9;
        }
        if (list[i].game_mode == 3) {
            char it[270];
            snprintf(it, sizeof it, "\xC2\xA7" "o%s", labels[i]);
            font_draw_shadow(it, (float)x, (float)ry, 0x90FFFFFFu);
        } else font_draw_shadow(labels[i], (float)x, (float)ry, 0xFFFFFFFFu);
        if (list_obj && list[i].game_mode != 3) {
            int x0 = x + name_width + 1, x1 = x0 + obj_width;
            if (x1 - x0 > 5) draw_scoreboard_values(g, list_obj, ry, list[i].name, x0, x1);
        }
        draw_ping(integrated ? 0 : list[i].ping, x - (heads ? 9 : 0) + column_width - 11, ry);
    }
    if (footer_lines > 0) {
        y += rows * 9 + 1;
        gui_draw_rect(sw / 2 - total / 2 - 1, y - 1, sw / 2 + total / 2 + 1, y + footer_lines * 9, 0x80000000u);
        const char *p = footer;
        for (int i = 0; i < footer_lines; i++) {
            char line[256];
            const char *nl = strchr(p, '\n');
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len >= sizeof line) len = sizeof line - 1;
            memcpy(line, p, len);
            line[len] = 0;
            font_draw_shadow(line, (float)(sw / 2 - font_width(line) / 2), (float)y, 0xFFFFFFFFu);
            y += 9;
            p = nl ? nl + 1 : p + len;
        }
    }
    glDisable(GL_BLEND);
    free(labels);
    free(list);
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
        /* [luagui] ForgeHooksClient.bossBarRenderPre: RenderGameOverlayEvent.BossInfo for this bar - cancelled, it is
         * not drawn; the next bar is getIncrement() lower - and bossBarRenderPost after it */
        ModHudInfo bi;
        memset(&bi, 0, sizeof bi);
        bi.boss_name = b->name;
        bi.boss_percent = b->percent;
        bi.boss_color = color;
        bi.boss_overlay = overlay;
        bi.boss_x = x;
        bi.boss_y = y;
        bi.boss_increment = 10 + 9;
        bi.boss_darken = (b->flags & 1) != 0;
        bi.boss_music = (b->flags & 2) != 0;
        bi.boss_fog = (b->flags & 4) != 0;
        memcpy(bi.boss_uuid, b->uuid, 16);   /* [forgegui] the Forge layer's answer for this bar (mods.c) */
        if (g_hud_overlay_hook && !mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 0, g->partial, sw, g->scaled_height, &bi)) {
            y += bi.boss_increment;
            mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 1, g->partial, sw, g->scaled_height, NULL);
            if (y >= g->scaled_height / 3) break;
            continue;
        }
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
        y += g_hud_overlay_hook ? bi.boss_increment : 10 + 9;
        if (g_hud_overlay_hook) mods_event_render_overlay_ex(HUD_EL_BOSSINFO, 1, g->partial, sw, g->scaled_height, NULL);
        if (y >= g->scaled_height / 3) break;
    }
    tex_bind("textures/gui/icons.png");
    glColor4f(1, 1, 1, 1);
}

/* GuiIngame.renderScoreboard (commands agent: exact layout; also drawn for the single player scoreboard mirror).
 * Both overlays belong to renderGameOverlay, so F1 hides them. */
/* GuiIngame.renderScoreboard, called by hud_draw (gui.c) where renderGameOverlay draws it: after the titles,
 * before the chat (the boss bars come earlier, after the attack indicator) */
void net_sidebar_draw(Game *g) {
    if (!net_in_play() && (!g->world || g->world->is_remote)) return;
    const NetObjective *o = net_sidebar_objective();
    if (!o) return;
    const NetScore *rows[15];
    int n = net_sidebar_rows(rows, 15);
    if (n == 0) return;
    int width = font_width(o->display);
    char names[15][320], values[15][24];
    for (int i = 0; i < n; i++) {
        net_team_decorate(rows[i]->entry, names[i], sizeof names[i]);
        snprintf(values[i], sizeof values[i], "\xC2\xA7" "c%d", rows[i]->value);
        char line[360];
        snprintf(line, sizeof line, "%s: %s", names[i], values[i]);
        int w = font_width(line);
        if (w > width) width = w;
    }
    int bottom = g->scaled_height / 2 + n * 9 / 3;
    int left = g->scaled_width - width - 3;
    int right = g->scaled_width - 3 + 2;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (int i = 0; i < n; i++) {
        int y = bottom - (i + 1) * 9;
        gui_draw_rect(left - 2, y, right, y + 9, 0x50000000u);
        font_draw(names[i], (float)left, (float)y, 0xFFFFFFFFu);
        font_draw(values[i], (float)(right - font_width(values[i])), (float)y, 0xFFFFFFFFu);
        if (i == n - 1) {   /* the title sits above the top row */
            gui_draw_rect(left - 2, y - 9 - 1, right, y - 1, 0x60000000u);
            gui_draw_rect(left - 2, y - 1, right, y, 0x50000000u);
            font_draw(o->display, (float)(left + width / 2 - font_width(o->display) / 2), (float)(y - 9), 0xFFFFFFFFu);
        }
    }
    glDisable(GL_BLEND);
}

/* ================================================================== chat click / hover events */
/* GuiNewChat.getChatComponent: hud_chat_component_at (gui.c) finds the component under the pointer in the drawn
 * lines - the message it came from and its place in it - and the message's events say what that component does. */
/* the event of a message's component that starts at off (the innermost span there), or NULL */
const NetTextEvent *chat_event_in(const char *text, int off) {
    if (!text) return NULL;
    for (int k = 0; k < 64; k++) {
        if (!g_chat_events[k].count || strcmp(g_chat_events[k].text, text)) continue;
        const NetTextEvent *found = NULL;   /* the innermost span: spans are recorded parent first */
        for (int e = 0; e < g_chat_events[k].count; e++) {
            const NetTextEvent *ev = &g_chat_events[k].events[e];
            if (off >= ev->start && off < ev->end) found = ev;
        }
        return found;
    }
    return NULL;
}

const NetTextEvent *chat_event_at(Game *g, int mouse_x, int mouse_y) {
    (void)mouse_x; (void)mouse_y;   /* (getChatComponent reads Mouse.getX / getY itself) */
    int off = 0;
    const char *text = hud_chat_component_at(g, &off);
    return text ? chat_event_in(text, off) : NULL;
}

/* ================================================================== a Forge mod's screens
 * FML's OpenGui (net_client.c) reaches the Forge layer, which asks the mod's IGuiHandler for its client element and
 * comes back here with it. A GuiContainer becomes a container screen over the window's slots, laid out where the
 * mod's client Container puts them, with the mod's GuiContainer drawing its two layers and its buttons (its drawing
 * calls are recorded and replayed by the Forge layer); any other GuiScreen becomes a screen of its own that the
 * mod draws and handles entirely. */
NetForgeGuiHooks g_net_forge_gui_hooks;

typedef struct {
    NetWinExt base;              /* first: net_handle_click and the rest read the window id through it */
    int handle;
    const NetForgeGuiHooks *h;   /* [luagui] whose screen it is: the Forge layer's hooks or a Lua container's */
    ItemStack synced[NET_MAX_WINDOW_SLOTS];   /* what the mod's client Container was last given of its own slots */
} ForgeWinExt;

int stack_tags_equal(const ItemStack *a, const ItemStack *b);       /* item.c */
static int same_stack(const ItemStack *a, const ItemStack *b) {   /* ItemStack.areItemStacksEqual */
    if (stack_empty(a) && stack_empty(b)) return 1;
    if (stack_empty(a) || stack_empty(b)) return 0;
    return a->count == b->count && a->id == b->id && a->damage == b->damage && stack_tags_equal(a, b);
}

/* the window's own slots as the server (and this client's prediction of a click) left them, into the mod's client
 * Container, as vanilla's client puts every SPacketSetSlot into the open Container: a mod's screen that draws from
 * its Container's slots (Twilight Forest's uncrafting table, which shows the uncrafted items in the grid it draws)
 * draws what the window holds */
static void forge_sync_slots(ContainerScreen *cs) {
    ForgeWinExt *x = (ForgeWinExt *)cs->ext;
    if (!x->h->slot) return;
    for (int i = 0; i < cs->c.count && i < NET_MAX_WINDOW_SLOTS; i++) {
        const ItemStack *st = cs->c.slots[i].st;
        if (cs->c.slots[i].inv != INV_TILE || !st || same_stack(st, &x->synced[i])) continue;
        stack_free(&x->synced[i]);
        x->synced[i] = stack_copy(st);
        x->h->slot(x->handle, i, st);
    }
}

static int forge_handle_of(ContainerScreen *cs) { return ((ForgeWinExt *)cs->ext)->handle; }
static const NetForgeGuiHooks *forge_hooks_of(ContainerScreen *cs) { return ((ForgeWinExt *)cs->ext)->h; }

/* the mod's slots answer for themselves in the client's prediction of a click, as its client Container's Slot
 * objects do in vanilla (an output slot takes nothing, a slot that holds one item holds one) */
static int forge_client_valid(Container *c, int i, const ItemStack *st) {
    ForgeWinExt *x = c->owner;
    if (!x->h->slot_rule || c->slots[i].inv != INV_TILE) return 1;
    return x->h->slot_rule(x->handle, i, 0, st);
}
static int forge_client_limit(Container *c, int i) {
    ForgeWinExt *x = c->owner;
    if (!x->h->slot_rule || c->slots[i].inv != INV_TILE) return 64;
    return x->h->slot_rule(x->handle, i, 1, NULL);
}
static int forge_client_can_take(Container *c, int i) {
    ForgeWinExt *x = c->owner;
    if (!x->h->slot_rule || c->slots[i].inv != INV_TILE) return 1;
    return x->h->slot_rule(x->handle, i, 2, NULL);
}

static void forge_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g;
    forge_sync_slots(cs);
    if (forge_hooks_of(cs)->draw) forge_hooks_of(cs)->draw(forge_handle_of(cs), 0, mx, my, partial);
    glColor4f(1, 1, 1, 1);
}

static void forge_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g;
    if (forge_hooks_of(cs)->draw) forge_hooks_of(cs)->draw(forge_handle_of(cs), 1, mx, my, 0.0f);
    glColor4f(1, 1, 1, 1);
}

/* [luasys] renderHoveredToolTip of the mod's subclass: what is under the pointer to its hook, as vanilla's
 * hoveredSlot (nothing while an item is held, as vanilla draws no tooltip then) */
static int forge_tooltip(ContainerScreen *cs, Game *g, int mx, int my) {
    const NetForgeGuiHooks *h = forge_hooks_of(cs);
    if (!h->tooltip) return 0;
    int i = g->player && stack_empty(&g->player->cursor) ? cs->hovered : -1;
    const ItemStack *st = i >= 0 && i < cs->c.count ? cs->c.slots[i].st : NULL;
    return h->tooltip(forge_handle_of(cs), i, st, mx, my);
}

static void forge_post(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g;
    if (forge_hooks_of(cs)->draw) forge_hooks_of(cs)->draw(forge_handle_of(cs), 2, mx, my, partial);
    glColor4f(1, 1, 1, 1);
}

/* GuiContainer.keyTyped of the mod's subclass first (a text field it shows); a key that reaches vanilla's own
 * keyTyped (Esc, the inventory key, the hotbar, pick and drop) is the engine container screen's */
static int forge_pre_key(ContainerScreen *cs, Game *g, int key, uint32_t chr) {
    (void)g;
    return forge_hooks_of(cs)->key && forge_hooks_of(cs)->key(forge_handle_of(cs), chr, key);
}

static int forge_pre_click(ContainerScreen *cs, Game *g, int mx, int my, int button) {
    (void)g;
    return forge_hooks_of(cs)->mouse && forge_hooks_of(cs)->mouse(forge_handle_of(cs), mx, my, button, 1);
}

static void forge_win_close(ContainerScreen *cs, Game *g) {
    int h = forge_handle_of(cs);
    ForgeWinExt *x = (ForgeWinExt *)cs->ext;
    const NetForgeGuiHooks *hk = x->h;
    for (int i = 0; i < NET_MAX_WINDOW_SLOTS; i++) stack_free(&x->synced[i]);
    net_win_close(cs, g);
    if (hk->closed) hk->closed(h);
}

static int forge_win_tick(ContainerScreen *cs, Game *g) {
    if (net_win_tick(cs, g)) return 1;
    if (forge_hooks_of(cs)->tick) forge_hooks_of(cs)->tick(forge_handle_of(cs));
    return 0;
}

static void forge_layout(ContainerScreen *cs, Game *g) {
    if (forge_hooks_of(cs)->resize) forge_hooks_of(cs)->resize(forge_handle_of(cs), g->scaled_width, g->scaled_height);
}

/* shift-click prediction: the server's rule (server_window.c, transfer_forge), own slots first or not */
static ItemStack forge_transfer(Container *c, int n) {
    NetWinExt *x = c->owner;
    ForgeWinExt *fx = c->owner;
    ItemStack ret = stack_make(0, 0, 0);
    int own_first = 1;
    /* [luagui] a Lua container's own transferStackInSlot, which the client runs as the server does */
    if (fx->h->transfer && fx->h->transfer(fx->handle, c, n, &ret)) return ret;
    for (int i = 0; i < c->count; i++)
        if ((c->slots[i].inv == INV_TILE) != (i < x->container_slots)) own_first = 0;
    if (own_first) return transfer_tile_then_player(c, n, x->container_slots, 0);
    return stack_make(0, 0, 0);          /* the server's answer (SPacketSetSlot) does the rest */
}

Screen *net_gui_forge_container(Game *g, int window_id, int handle, int xsize, int ysize, const int *slots, int n) {
    return net_gui_forge_container_hooks(g, window_id, handle, xsize, ysize, slots, n, &g_net_forge_gui_hooks);
}

Screen *net_gui_forge_container_hooks(Game *g, int window_id, int handle, int xsize, int ysize, const int *slots, int n,
                                      const NetForgeGuiHooks *hooks) {
    Player *p = g->player;
    if (!p || n < 0 || n > NET_MAX_WINDOW_SLOTS || window_id != g_net.window_id) return NULL;
    ContainerScreen *cs = container_screen_alloc(NW_UNKNOWN);
    ForgeWinExt *x = xcalloc(1, sizeof *x);
    cs->ext = x;
    x->base.window_id = window_id;
    x->base.type = NW_UNKNOWN;
    x->handle = handle;
    x->h = hooks ? hooks : &g_net_forge_gui_hooks;
    cs->xsize = xsize;
    cs->ysize = ysize;
    cs->handle_click = net_handle_click;
    cs->on_close = forge_win_close;
    cs->on_tick = forge_win_tick;
    cs->draw_bg = forge_bg;
    cs->draw_fg = forge_fg;
    cs->draw_post = forge_post;
    cs->hovered_tooltip = forge_tooltip;
    cs->pre_click = forge_pre_click;
    cs->pre_key = forge_pre_key;
    cs->layout = forge_layout;
    Container *c = &cs->c;
    c->owner = x;
    c->transfer = forge_transfer;
    c->custom_valid = forge_client_valid;
    c->custom_limit = forge_client_limit;
    c->custom_can_take = forge_client_can_take;
    g_net.window_layout_count = n;
    int own = 0;
    for (int i = 0; i < n; i++) {
        int code = slots[i * 3], sx = slots[i * 3 + 1], sy = slots[i * 3 + 2];
        g_net.window_layout[i] = code;
        if (code >= 0) {
            if (code >= own) own = code + 1;
            container_add(c, net_window_slot(window_id, i), INV_TILE, code, sx, sy, SK_CUSTOM);
        } else {
            int j = -1 - code;
            ItemStack *st = j < 36 ? &p->main[j] : j < 40 ? &p->armor[j - 36] : &p->offhand;
            container_add(c, st, INV_PLAYER, j, sx, sy, SK_NORMAL);
        }
    }
    x->base.container_slots = own;
    g_net.window_slot_count = own;
    return screen_new(&CONTAINER_SCREEN_CLASS, cs);
}

/* ---- any other GuiScreen: the mod's drawScreen, mouse and keys ---- */
typedef struct { int handle, button, last_mx, last_my; const NetForgeGuiHooks *h; } ForgeScreen;

static void fs_init(Screen *s, Game *g) {
    ForgeScreen *f = s->data;
    (void)g;
    if (f->h->resize) f->h->resize(f->handle, s->width, s->height);
}
static void fs_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ForgeScreen *f = s->data;
    (void)g;
    /* vanilla hands a screen every move of the pointer while a button is held (GuiScreen.mouseClickMove, a list's
     * scroll bar): the engine has no such event for a screen, so a move between frames is one */
    if (f->button >= 0 && plat_mouse_down(f->button) && (mx != f->last_mx || my != f->last_my) && f->h->drag)
        f->h->drag(f->handle, mx, my, f->button);
    f->last_mx = mx;
    f->last_my = my;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (f->h->draw) f->h->draw(f->handle, 0, mx, my, partial);
    glColor4f(1, 1, 1, 1);
}
static void fs_tick(Screen *s, Game *g) {
    ForgeScreen *f = s->data;
    (void)g;
    if (f->h->tick) f->h->tick(f->handle);
}
static void fs_key(Screen *s, Game *g, int key, uint32_t chr) {
    ForgeScreen *f = s->data;
    (void)g;
    if (f->h->key) f->h->key(f->handle, chr, key);
}
static void fs_down(Screen *s, Game *g, int x, int y, int button) {
    ForgeScreen *f = s->data;
    (void)g;
    f->button = button;
    f->last_mx = x;
    f->last_my = y;
    if (f->h->mouse) f->h->mouse(f->handle, x, y, button, 1);
}
static void fs_up(Screen *s, Game *g, int x, int y, int button) {
    ForgeScreen *f = s->data;
    (void)g;
    if (button == f->button) f->button = -1;
    if (f->h->mouse) f->h->mouse(f->handle, x, y, button, 0);
}
static void fs_drag(Screen *s, Game *g, int x, int y, int button) {
    ForgeScreen *f = s->data;
    (void)g;
    if (f->h->drag) f->h->drag(f->handle, x, y, button);
}
static void fs_wheel(Screen *s, Game *g, int delta) {
    ForgeScreen *f = s->data;
    int mx = 0, my = 0;
    plat_get_mouse(&mx, &my);
    if (delta && f->h->wheel)
        f->h->wheel(f->handle, mx / g->scale_factor, my / g->scale_factor, delta);
}
static void fs_closed(Screen *s, Game *g) {
    ForgeScreen *f = s->data;
    (void)g;
    if (f->h->closed) f->h->closed(f->handle);
}
static void fs_close(Screen *s, Game *g) {
    (void)g;
    free(s->data);
}
static const ScreenClass FORGE_SCREEN_CLASS = {
    "GuiScreen (Forge)", fs_init, fs_draw, fs_tick, fs_key, fs_down, fs_up, fs_drag, fs_wheel, fs_close, 0, fs_closed};
/* the same, for a screen whose doesGuiPauseGame is true (vanilla's default: a mod's options screen) */
static const ScreenClass FORGE_PAUSE_SCREEN_CLASS = {
    "GuiScreen (Forge)", fs_init, fs_draw, fs_tick, fs_key, fs_down, fs_up, fs_drag, fs_wheel, fs_close, 1, fs_closed};

Screen *net_gui_forge_screen(Game *g, int handle) { return net_gui_forge_screen_hooks(g, handle, &g_net_forge_gui_hooks); }

Screen *net_gui_forge_screen_hooks(Game *g, int handle, const NetForgeGuiHooks *hooks) {
    ForgeScreen *f = xcalloc(1, sizeof *f);
    (void)g;
    f->handle = handle;
    f->button = -1;
    f->h = hooks ? hooks : &g_net_forge_gui_hooks;
    int pauses = f->h->pauses && f->h->pauses(handle);
    return screen_new(pauses ? &FORGE_PAUSE_SCREEN_CLASS : &FORGE_SCREEN_CLASS, f);
}
