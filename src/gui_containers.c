/* gui_containers.c - block container screens: GuiChest (single/double chest, ender chest), GuiCrafting, GuiFurnace,
 * GuiDispenser (dispenser/dropper), GuiHopper, GuiBrewingStand, GuiShulkerBox (GuiEnchantment, GuiBeacon and GuiRepair
 * live in gui_enchant.c). Tile inventories are read from / written to the chunk tile entity NBT ("Items"). */
#include "advancements.h"
#include "net.h"            /* net_active: server driven containers live in net_gui.c */
#include "render_tile.h"
#include "gui_container.h"
#include "textures.h"
#include "blocks_internal.h"
#include "gui_enchant.h"
#include "tile_tick.h"
#include "mods.h"          /* ModGuiDef: the types only, reached through hooks (see below) */
#include <stdlib.h>
#include <string.h>

int  stack_tags_equal(const ItemStack *a, const ItemStack *b);

/* GuiKind (blocks_containers.c) */
enum {
    GUI_CHEST, GUI_ENDER_CHEST, GUI_CRAFTING_TABLE, GUI_FURNACE, GUI_ENCHANTING_TABLE, GUI_BREWING_STAND, GUI_BEACON,
    GUI_HOPPER, GUI_DISPENSER, GUI_SHULKER_BOX, GUI_ANVIL
};
/* the editor screens of gui_command.c: 30 = BlockCommandBlock (blocks_redstone.c), 31 = BlockStructure,
 * 104 = EntityMinecartCommandBlock (x = entity id) */
enum { GUI_COMMAND_BLOCK = 30, GUI_STRUCTURE_BLOCK = 31, GUI_ENTITY_MINECART_COMMAND_BLOCK = 104 };
/* a mod screen (mods.h): GUI_MOD_FIRST + the screen's index in the mod registry */
enum { GUI_MOD_FIRST = 200 };

#define ID_DISPENSER 23
#define ID_DROPPER 158
#define ID_BREWING_STAND 117
#define ID_ENCHANTING_TABLE 116
#define ID_ENDER_CHEST 130

/* InventoryEnderChest of the local player. Not part of the Player struct; player.c persists it through
 * gui_ender_items_load / gui_ender_items_save (EntityPlayer "EnderItems"). */
static ItemStack g_ender_items[27];

ItemStack *gui_ender_items(void) { return g_ender_items; }

/* InventoryEnderChest.loadInventoryFromNBT: clears, then fills from the player's "EnderItems" list (Slot bytes) */
void gui_ender_items_load(const Nbt *player_tag) {
    for (int i = 0; i < 27; i++) { stack_free(&g_ender_items[i]); g_ender_items[i] = stack_make(0, 0, 0); }
    const Nbt *list = player_tag ? nbt_get(player_tag, "EnderItems") : NULL;
    if (!list || list->type != TAG_LIST) return;
    for (int i = 0; i < list->count; i++) {
        const Nbt *c = list->children[i];
        int slot = (int)(nbt_int(c, "Slot", -1) & 255);
        if (slot < 0 || slot >= 27) continue;
        stack_free(&g_ender_items[slot]);
        g_ender_items[slot] = stack_from_nbt(c);
        if (stack_empty(&g_ender_items[slot])) stack_free(&g_ender_items[slot]);
    }
}

/* InventoryEnderChest.saveInventoryToNBT: appends the "EnderItems" list (always present, possibly empty) */
void gui_ender_items_save(Nbt *player_tag) {
    if (!player_tag) return;
    Nbt *list = nbt_new(TAG_LIST, "EnderItems");
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < 27; i++) {
        if (stack_empty(&g_ender_items[i])) continue;
        Nbt *c = stack_to_nbt(&g_ender_items[i], NULL);
        Nbt *slot = nbt_new(TAG_BYTE, "Slot");     /* vanilla writes Slot first */
        slot->v.i = (int8_t)i;
        c->children = xrealloc(c->children, sizeof(Nbt *) * (size_t)(c->count + 1));
        memmove(c->children + 1, c->children, sizeof(Nbt *) * (size_t)c->count);
        c->children[0] = slot;
        c->count++;
        nbt_add(list, c);
    }
    nbt_add(player_tag, list);
}

typedef struct {
    int count;              /* number of tiles (1, or 2 for a double chest) */
    int pos[2][3];          /* tile positions; pos[0] backs slots [0, per_tile) */
    int per_tile;
    ItemStack items[54];
    int block_ids[2];
    char name[128];         /* display name (custom or translated) */
    /* extra per kind */
    CraftState craft;
    ItemStack misc[3];      /* enchanting item/lapis, anvil inputs/output, beacon payment */
    int furnace_burn, furnace_item_burn, furnace_cook, furnace_cook_total;
    int brew_time, brew_fuel;
    int ender;
} TileExt;

static TileExt *ext(ContainerScreen *cs) { return cs->ext; }

/* ================================================================== tile inventory IO */
static void tile_reload(ContainerScreen *cs, Game *g) {
    TileExt *t = ext(cs);
    if (!g->world || t->ender || t->count == 0) return;
    for (int k = 0; k < t->count; k++) {
        Nbt *nbt = tile_get(g->world, t->pos[k][0], t->pos[k][1], t->pos[k][2]);
        if (!nbt) continue;
        tile_items_load(nbt, t->items + k * t->per_tile, t->per_tile);
        if (cs->kind == GUI_FURNACE) {
            t->furnace_burn = (int)(int16_t)nbt_int(nbt, "BurnTime", 0);
            t->furnace_cook = (int)(int16_t)nbt_int(nbt, "CookTime", 0);
            t->furnace_cook_total = (int)(int16_t)nbt_int(nbt, "CookTimeTotal", 0);
            t->furnace_item_burn = tile_furnace_current_item_burn_time(g->world, t->pos[k][0], t->pos[k][1], t->pos[k][2]);
        } else if (cs->kind == GUI_BREWING_STAND) {
            t->brew_time = (int)(int16_t)nbt_int(nbt, "BrewTime", 0);
            t->brew_fuel = (int)(int8_t)nbt_int(nbt, "Fuel", 0);
        }
    }
}

static void tile_store(ContainerScreen *cs, Game *g) {
    TileExt *t = ext(cs);
    if (!g->world || t->ender || t->count == 0) return;
    for (int k = 0; k < t->count; k++) {
        Nbt *nbt = tile_get_or_create(g->world, t->pos[k][0], t->pos[k][1], t->pos[k][2]);
        if (!nbt) continue;
        if (cs->kind == GUI_FURNACE) {
            /* TileEntityFurnace.setInventorySlotContents(0, different item): restart cooking */
            ItemStack old[3] = {{0}};
            tile_items_load(nbt, old, 3);
            if (!(st_item_equal(&old[0], &t->items[0]) && stack_tags_equal(&old[0], &t->items[0]))) {
                nbt_set_int(nbt, TAG_SHORT, "CookTimeTotal", 200);
                nbt_set_int(nbt, TAG_SHORT, "CookTime", 0);
            }
            for (int i = 0; i < 3; i++) stack_free(&old[i]);
        }
        tile_items_save(g->world, nbt, t->items + k * t->per_tile, t->per_tile);
    }
}

static void tile_after_click(ContainerScreen *cs, Game *g) { tile_store(cs, g); }

/* reload the tile contents before every click so ticking tile entities are never overwritten with stale data */
static void tile_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    tile_reload(cs, g);
    cs_default_handle_click(cs, g, slot, button, type);
}

static double dist_sq_to(Game *g, int x, int y, int z) {
    Entity *e = &g->player->e;
    double dx = e->posX - (x + 0.5), dy = e->posY - (y + 0.5), dz = e->posZ - (z + 0.5);
    return dx * dx + dy * dy + dz * dz;
}

/* Container.canInteractWith for block containers */
static int tile_usable(ContainerScreen *cs, Game *g) {
    TileExt *t = ext(cs);
    if (!g->world) return 0;
    for (int k = 0; k < t->count; k++) {
        int id = BS_ID(world_get_state(g->world, t->pos[k][0], t->pos[k][1], t->pos[k][2]));
        int ok = id == t->block_ids[k] || (cs->kind == GUI_FURNACE && (id == ID_FURNACE || id == ID_LIT_FURNACE)) ||
                 (cs->kind == GUI_SHULKER_BOX && id >= 219 && id <= 234);
        if (!ok) return 0;
        if (dist_sq_to(g, t->pos[k][0], t->pos[k][1], t->pos[k][2]) > 64.0) return 0;
    }
    return 1;
}

static int tile_tick(ContainerScreen *cs, Game *g) {
    if (!tile_usable(cs, g)) {
        game_display_screen(g, NULL);
        return 1;
    }
    tile_reload(cs, g);
    return 0;
}

/* TileEntityChest/EnderChest/ShulkerBox numPlayersUsing: drives the lid animation of the opened tiles */
static void lids_set(ContainerScreen *cs, int open) {
    TileExt *t = ext(cs);
    if (cs->kind != GUI_CHEST && cs->kind != GUI_ENDER_CHEST && cs->kind != GUI_SHULKER_BOX) return;
    Game *g = &g_game;
    /* TileEntityChest / TileEntityShulkerBox.openInventory / closeInventory do nothing for spectators, so their lids
     * stay shut (the ender chest has no spectator check, but a spectator can never open one) */
    if (g->player && g->player->game_type == 3 && cs->kind != GUI_ENDER_CHEST) return;
    for (int k = 0; k < t->count; k++) {
        render_tile_set_chest_open(t->pos[k][0], t->pos[k][1], t->pos[k][2], open);
        /* IInventory.openInventory / closeInventory (numPlayersUsing, block event 1, trapped chest power, shulker
         * lid and sounds), once per tile position (both halves of InventoryLargeChest) */
        if (g->world && g->player) tile_container_use(g->world, t->pos[k][0], t->pos[k][1], t->pos[k][2], open ? 1 : -1, &g->player->e);
    }
}

static void tile_close(ContainerScreen *cs, Game *g) {
    if (g->world && tile_usable(cs, g)) tile_store(cs, g);
    TileExt *t = ext(cs);
    lids_set(cs, 0);
    if (!t->ender) for (int i = 0; i < 54; i++) stack_free(&t->items[i]);
}

static void set_name(TileExt *t, Game *g, const char *def_key) {
    const char *custom = NULL;
    for (int k = 0; k < t->count && !custom; k++) {
        Nbt *nbt = g->world ? tile_get(g->world, t->pos[k][0], t->pos[k][1], t->pos[k][2]) : NULL;
        const char *c = nbt ? nbt_string(nbt, "CustomName", NULL) : NULL;
        if (c && c[0]) custom = c;
    }
    snprintf(t->name, sizeof t->name, "%s", custom ? custom : i18n(def_key));
}

static void draw_bg_full(ContainerScreen *cs) {
    tex_bind(cs->texture);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
}

static void fg_title_left(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    cs_draw_label(ext(cs)->name, 8, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static void fg_title_centered(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    const char *name = ext(cs)->name;
    cs_draw_label(name, cs->xsize / 2 - font_width(name) / 2, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static void bg_simple(ContainerScreen *cs, Game *g, int mx, int my, float partial) { (void)g; (void)mx; (void)my; (void)partial; draw_bg_full(cs); }

static ContainerScreen *tile_screen(int kind, const char *texture) {
    ContainerScreen *cs = container_screen_alloc(kind);
    cs->ext = xcalloc(1, sizeof(TileExt));
    cs->texture = texture;
    cs->draw_bg = bg_simple;
    cs->draw_fg = fg_title_centered;
    cs->on_tick = tile_tick;
    cs->on_close = tile_close;
    cs->after_click = tile_after_click;
    cs->handle_click = tile_handle_click;
    return cs;
}

static void add_tile(TileExt *t, Game *g, int x, int y, int z) {
    int k = t->count++;
    t->pos[k][0] = x; t->pos[k][1] = y; t->pos[k][2] = z;
    t->block_ids[k] = g->world ? BS_ID(world_get_state(g->world, x, y, z)) : 0;
    if (g->world) tile_get_or_create(g->world, x, y, z);
}

/* ================================================================== chests */
static ItemStack transfer_chest(Container *c, int n) {
    TileExt *t = c->owner;
    return transfer_tile_then_player(c, n, t->per_tile * (t->ender ? 1 : t->count), 0);
}

static void chest_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    int rows = (cs->ysize - 114) / 18;
    tex_bind("textures/gui/container/generic_54.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, rows * 18 + 17);
    gui_draw_tex(cs->left, cs->top + rows * 18 + 17, 0, 126, cs->xsize, 96);
}

/* ================================================================== mod screens (mods.h: ModGuiDef)
 *
 * Forge's IGuiHandler: a mod calls player.openGui(mod, id, world, x, y, z) and FML asks the handler for a
 * Container for the server and a GuiContainer for the client. A mod screen here is rows x 9 slots over storage
 * the mod owns, drawn on vanilla's generic_54 background, which is the shape of most Forge mod screens.
 *
 * The storage belongs to the screen definition rather than to a block position - one inventory per screen, like
 * the ender chest rather than like a chest - because per-position storage needs a tile entity, and tile entities
 * are on ch. 19's list rather than in this slice. A mod that wants two independent machines registers two
 * screens today.
 */
/* mods.h, and reached through pointers for the reason g_mods_creative_hook is: gui_containers.o is linked into
 * test programs that have no mod loader, and a direct call would drag mods.o and LuaJIT into every one of them.
 * Both are NULL until mods_init runs, which makes screen_mod_container return NULL and nothing else happen. */
const ModGuiDef *(*g_mods_gui_lookup_hook)(int index, ItemStack **storage);
void (*g_mods_gui_click_hook)(int index);

typedef struct { const ModGuiDef *def; } ModGuiExt;

static void mod_gui_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    const ModGuiDef *d = ((ModGuiExt *)cs->ext)->def;
    char key[160];
    const char *title;
    (void)g; (void)mx; (void)my;
    /* the .lang entry wins over the manifest string, the same way a block's display name does */
    snprintf(key, sizeof key, "container.%s.%s", d->mod, d->name);
    title = i18n_has(key) ? i18n(key) : d->title;
    cs_draw_label(title, 8, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static ItemStack transfer_mod_gui(Container *c, int n) {
    const ModGuiDef *d = ((ModGuiExt *)c->owner)->def;
    return transfer_tile_then_player(c, n, d->rows * 9, 0);
}

/* Container.detectAndSendChanges is where vanilla notices a machine's inventory moved; this is the same point,
 * and it is why on_click fires after the click rather than instead of it: a mod sees the result of the move, as
 * an IInventory.markDirty listener does, and cannot silently refuse one. */
static void mod_gui_after_click(ContainerScreen *cs, Game *g) {
    const ModGuiDef *d = ((ModGuiExt *)cs->ext)->def;
    (void)g;
    if (d->has_click && g_mods_gui_click_hook) g_mods_gui_click_hook(d->index);
}

Screen *screen_mod_container(Game *g, int index) {
    ItemStack *storage = NULL;
    const ModGuiDef *d = g_mods_gui_lookup_hook ? g_mods_gui_lookup_hook(index, &storage) : NULL;
    ContainerScreen *cs;
    ModGuiExt *ext;
    Container *c;
    int rows, off;
    if (!d || !storage || !g->player) return NULL;
    rows = d->rows;
    cs = container_screen_alloc(GUI_MOD_FIRST + index);
    ext = xcalloc(1, sizeof *ext);
    ext->def = d;
    cs->ext = ext;
    cs->texture = "textures/gui/container/generic_54.png";
    cs->ysize = 114 + rows * 18;
    cs->draw_bg = chest_bg;               /* generic_54 is drawn in two pieces for any row count */
    cs->draw_fg = mod_gui_fg;
    cs->after_click = mod_gui_after_click;
    c = &cs->c;
    for (int r = 0; r < rows; r++)
        for (int i = 0; i < 9; i++) container_add(c, &storage[i + r * 9], INV_TILE, i + r * 9, 8 + i * 18, 18 + r * 18, SK_NORMAL);
    off = (rows - 4) * 18;
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 9; i++) container_add(c, &g->player->main[i + (r + 1) * 9], INV_PLAYER, i + (r + 1) * 9, 8 + i * 18, 103 + r * 18 + off, SK_NORMAL);
    for (int i = 0; i < 9; i++) container_add(c, &g->player->main[i], INV_PLAYER, i, 8 + i * 18, 161 + off, SK_NORMAL);
    c->owner = ext;
    c->transfer = transfer_mod_gui;
    return container_screen_open(cs);
}

static Screen *open_chest(Game *g, int x, int y, int z, int ender) {
    ContainerScreen *cs = tile_screen(ender ? GUI_ENDER_CHEST : GUI_CHEST, "textures/gui/container/generic_54.png");
    TileExt *t = cs->ext;
    t->per_tile = 27;
    ItemStack *storage = t->items;
    if (ender) {
        t->ender = 1;
        t->count = 1;
        t->pos[0][0] = x; t->pos[0][1] = y; t->pos[0][2] = z;
        t->block_ids[0] = ID_ENDER_CHEST;
        storage = g_ender_items;
        snprintf(t->name, sizeof t->name, "%s", i18n("container.enderchest"));
        cs->handle_click = cs_default_handle_click;
        cs->after_click = NULL;
    } else {
        int id = BS_ID(world_get_state(g->world, x, y, z));
        /* BlockChest.getContainer: EnumFacing.Plane.HORIZONTAL order north, east, south, west */
        static const int DIRS[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        int other = -1;
        for (int i = 0; i < 4; i++)
            if (BS_ID(world_get_state(g->world, x + DIRS[i][0], y, z + DIRS[i][1])) == id) { other = i; break; }
        if (other == 3 || other == 0) {           /* west / north neighbour becomes the upper inventory */
            add_tile(t, g, x + DIRS[other][0], y, z + DIRS[other][1]);
            add_tile(t, g, x, y, z);
        } else {
            add_tile(t, g, x, y, z);
            if (other >= 0) add_tile(t, g, x + DIRS[other][0], y, z + DIRS[other][1]);
        }
        set_name(t, g, t->count == 2 ? "container.chestDouble" : "container.chest");
    }
    int rows = ender ? 3 : t->count * 3;
    cs->ysize = 114 + rows * 18;
    Container *c = &cs->c;
    for (int r = 0; r < rows; r++)
        for (int i = 0; i < 9; i++) container_add(c, &storage[i + r * 9], INV_TILE, i + r * 9, 8 + i * 18, 18 + r * 18, SK_NORMAL);
    int off = (rows - 4) * 18;
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 9; i++) container_add(c, &g->player->main[i + (r + 1) * 9], INV_PLAYER, i + (r + 1) * 9, 8 + i * 18, 103 + r * 18 + off, SK_NORMAL);
    for (int i = 0; i < 9; i++) container_add(c, &g->player->main[i], INV_PLAYER, i, 8 + i * 18, 161 + off, SK_NORMAL);
    c->owner = t;
    c->transfer = transfer_chest;
    cs->draw_bg = chest_bg;
    cs->draw_fg = fg_title_left;
    if (ender) cs->on_tick = NULL;
    tile_reload(cs, g);
    lids_set(cs, 1);
    return container_screen_open(cs);
}

/* ================================================================== crafting table */
static void workbench_changed(Container *c, int i) {
    if (c->slots[i].inv == INV_CRAFT_MATRIX) craft_recompute(&((TileExt *)c->owner)->craft);
}

static void workbench_on_take(Container *c, int i, ItemStack *taken) {
    (void)taken;
    if (c->slots[i].kind == SK_CRAFT_RESULT) craft_on_take(c, &((TileExt *)c->owner)->craft);
}

static int workbench_can_merge(Container *c, int i) { return c->slots[i].inv != INV_CRAFT_RESULT; }

static ItemStack transfer_workbench(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int fail;
    if (n == 0) fail = !container_merge(c, s2, 10, 46, 1);
    else if (n >= 10 && n < 37) fail = !container_merge(c, s2, 37, 46, 0);
    else if (n >= 37 && n < 46) fail = !container_merge(c, s2, 10, 37, 0);
    else fail = !container_merge(c, s2, 10, 46, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s2);
    c->dirty = 1;
    if (c->changed) c->changed(c, n);
    if (s2->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    ItemStack rest = stack_copy(s2);
    if (c->on_take) c->on_take(c, n, s2);
    if (n == 0 && c->g && c->g->player) player_toss_stack(c->g->player, rest, 0);
    else stack_free(&rest);
    return ret;
}

/* --- recipe book agent: GuiCrafting's GuiRecipeBook (button id 10 at guiLeft + 5, height/2 - 49) --- */
#define WORKBENCH_TEXTURE "textures/gui/container/crafting_table.png"
static RecipeBook *g_workbench_book;

static void workbench_book_button_pos(ContainerScreen *cs, Game *g, int *x, int *y) {
    *x = cs->left + 5;
    *y = g->scaled_height / 2 - 49;
}

static void workbench_layout(ContainerScreen *cs, Game *g) {
    int bx, by;
    if (!g_workbench_book) return;
    cs->left = recipe_book_layout(g_workbench_book, cs, g, g->scaled_width, g->scaled_height);
    workbench_book_button_pos(cs, g, &bx, &by);
    cs_book_button_init(cs, bx, by);
}

/* GuiCrafting.actionPerformed: the recipe button toggles the book ([forgegui3] a mod's button of its id too) */
static void workbench_book_action(Screen *s, Game *g, Button *act) {
    ContainerScreen *cs = s->data;
    if (act->id != 10) return;
    recipe_book_toggle(g_workbench_book, cs, g);
    workbench_book_button_pos(cs, g, &cs->book_button.x, &cs->book_button.y);
}

/* GuiCrafting.mouseClicked: the recipe book first; it taking the press, or a narrow screen's open book, returns before
 * super.mouseClicked - [forgegui4] no button of the list is pressed then, the mods' neither; then the buttons */
static int workbench_pre_click(ContainerScreen *cs, Game *g, int mx, int my, int button) {
    if (!g_workbench_book) return 0;
    int r = recipe_book_mouse_down(g_workbench_book, cs, g, mx, my, button);
    if (r == 1 || (recipe_book_narrow(g_workbench_book) && recipe_book_visible(g_workbench_book))) { screen_press_consumed(); return 1; }
    /* super.mouseClicked: the loop, then - [forgegui5] whatever it did - the slot code (cs_mouse_down) */
    if (cs_book_button_press(cs, mx, my, button, workbench_book_action) == 2) return 1;
    return 0;
}

/* GuiCrafting.handleMouseClick: GuiContainer's (the window click), then recipeBookGui.slotClicked(slot) - the ghost
 * recipe dropped for a click on a slot (not on none: -999 outside the window) numbered up to 9 */
static void workbench_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    cs_default_handle_click(cs, g, slot, button, type);
    if (slot >= 0) recipe_book_slot_clicked(g_workbench_book, slot);
}

static int workbench_pre_key(ContainerScreen *cs, Game *g, int key, uint32_t chr) {
    return g_workbench_book && recipe_book_key(g_workbench_book, cs, g, key, chr);
}

static void workbench_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)partial;
    if (g_workbench_book) recipe_book_draw(g_workbench_book, cs, g, mx, my);
    tex_bind(WORKBENCH_TEXTURE);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    if (g_workbench_book) cs_book_button_draw(cs, WORKBENCH_TEXTURE, 0, 168, mx, my);
}

static void workbench_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    cs_draw_label(i18n("container.crafting"), 28, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
    if (!g_workbench_book) return;
    glPushMatrix();                                  /* cs_draw_container is translated by guiLeft/guiTop */
    glTranslatef((float)-cs->left, (float)-cs->top, 0.0f);
    recipe_book_draw_ghost(g_workbench_book, cs, g);
    recipe_book_draw_tooltip(g_workbench_book, cs, g, mx, my);
    glPopMatrix();
}

static int workbench_tick(ContainerScreen *cs, Game *g) {
    TileExt *t = ext(cs);
    if (!g->world || BS_ID(world_get_state(g->world, t->pos[0][0], t->pos[0][1], t->pos[0][2])) != ID_CRAFTING_TABLE ||
        dist_sq_to(g, t->pos[0][0], t->pos[0][1], t->pos[0][2]) > 64.0) {
        game_display_screen(g, NULL);
        return 1;
    }
    if (g_workbench_book) recipe_book_tick(g_workbench_book, cs, g);
    return 0;
}

static void workbench_close(ContainerScreen *cs, Game *g) {
    craft_return_grid(&ext(cs)->craft, g->player);
    recipe_book_free(g_workbench_book);
    g_workbench_book = NULL;
}

static Screen *open_workbench(Game *g, int x, int y, int z) {
    ContainerScreen *cs = container_screen_alloc(GUI_CRAFTING_TABLE);
    TileExt *t = xcalloc(1, sizeof *t);
    cs->ext = t;
    t->pos[0][0] = x; t->pos[0][1] = y; t->pos[0][2] = z;
    t->craft.w = t->craft.h = 3;
    t->craft.first_grid_slot = 1;
    Container *c = &cs->c;
    container_add(c, &t->craft.result, INV_CRAFT_RESULT, 0, 124, 35, SK_CRAFT_RESULT);
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 3; i++) container_add(c, &t->craft.grid[i + r * 3], INV_CRAFT_MATRIX, i + r * 3, 30 + i * 18, 17 + r * 18, SK_NORMAL);
    container_add_player_inventory(c, g->player, 8, 84);
    c->owner = t;
    c->transfer = transfer_workbench;
    c->changed = workbench_changed;
    c->on_take = workbench_on_take;
    c->can_merge_slot = workbench_can_merge;
    cs->draw_bg = workbench_bg;
    cs->draw_fg = workbench_fg;
    cs->on_tick = workbench_tick;
    cs->on_close = workbench_close;
    /* --- recipe book agent --- */
    recipe_book_free(g_workbench_book);
    g_workbench_book = recipe_book_create(&t->craft);
    cs->layout = workbench_layout;
    cs->pre_click = workbench_pre_click;
    cs->pre_key = workbench_pre_key;
    cs->handle_click = workbench_handle_click;
    return container_screen_open(cs);
}

/* ================================================================== furnace */

/* SlotFurnaceOutput.onCrafting: [items] the statistic and the experience orbs are the server's (a client's world
 * does nothing here) */
static void furnace_award(Container *c, const ItemStack *out) {
    Player *p = c->g ? c->g->player : NULL;
    int n = c->removed;
    c->removed = 0;
    if (p) furnace_output_taken(&p->e, out, n);
}

static void furnace_on_take(Container *c, int i, ItemStack *taken) {
    if (c->slots[i].kind == SK_FURNACE_OUT) furnace_award(c, taken);
}

ItemStack gui_transfer_furnace(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int fail;
    if (n == 2) {
        fail = !container_merge(c, s2, 3, 39, 1);
        if (!fail) {
            int diff = ret.count - (stack_empty(s2) ? 0 : s2->count);
            if (diff > 0) { c->removed += diff; furnace_award(c, &ret); }
        }
    } else if (n == 1 || n == 0) {
        fail = !container_merge(c, s2, 3, 39, 0);
    } else {
        ItemStack r = furnace_smelting_result(s2);
        if (!stack_empty(&r)) fail = !container_merge(c, s2, 0, 1, 0);
        else if (furnace_is_fuel(s2)) fail = !container_merge(c, s2, 1, 2, 0);
        else if (n >= 3 && n < 30) fail = !container_merge(c, s2, 30, 39, 0);
        else fail = n >= 30 && n < 39 && !container_merge(c, s2, 3, 30, 0);
    }
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s2);
    c->dirty = 1;
    if (s2->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (c->on_take && n != 2) c->on_take(c, n, s2);
    return ret;
}

static void furnace_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    TileExt *t = ext(cs);
    draw_bg_full(cs);
    if (t->furnace_burn > 0) {
        int total = t->furnace_item_burn ? t->furnace_item_burn : 200;
        int k = t->furnace_burn * 13 / total;
        gui_draw_tex(cs->left + 56, cs->top + 36 + 12 - k, 176, 12 - k, 14, k + 1);
    }
    int prog = t->furnace_cook_total == 0 || t->furnace_cook == 0 ? 0 : t->furnace_cook * 24 / t->furnace_cook_total;
    gui_draw_tex(cs->left + 79, cs->top + 34, 176, 14, prog + 1, 16);
}

static Screen *open_furnace(Game *g, int x, int y, int z) {
    ContainerScreen *cs = tile_screen(GUI_FURNACE, "textures/gui/container/furnace.png");
    TileExt *t = cs->ext;
    t->per_tile = 3;
    add_tile(t, g, x, y, z);
    set_name(t, g, "container.furnace");
    Container *c = &cs->c;
    container_add(c, &t->items[0], INV_TILE, 0, 56, 17, SK_NORMAL);
    container_add(c, &t->items[1], INV_TILE, 1, 56, 53, SK_FURNACE_FUEL);
    container_add(c, &t->items[2], INV_TILE, 2, 116, 35, SK_FURNACE_OUT);
    container_add_player_inventory(c, g->player, 8, 84);
    c->owner = t;
    c->transfer = gui_transfer_furnace;
    c->on_take = furnace_on_take;
    cs->draw_bg = furnace_bg;
    tile_reload(cs, g);
    return container_screen_open(cs);
}

/* ================================================================== dispenser / hopper / shulker box */
static ItemStack transfer_dispenser(Container *c, int n) { return transfer_tile_then_player(c, n, 9, 1); }
static ItemStack transfer_hopper(Container *c, int n) { return transfer_tile_then_player(c, n, 5, 0); }
static ItemStack transfer_shulker(Container *c, int n) { return transfer_tile_then_player(c, n, 27, 0); }

static Screen *open_dispenser(Game *g, int x, int y, int z) {
    ContainerScreen *cs = tile_screen(GUI_DISPENSER, "textures/gui/container/dispenser.png");
    TileExt *t = cs->ext;
    t->per_tile = 9;
    add_tile(t, g, x, y, z);
    set_name(t, g, t->block_ids[0] == ID_DROPPER ? "container.dropper" : "container.dispenser");
    Container *c = &cs->c;
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 3; i++) container_add(c, &t->items[i + r * 3], INV_TILE, i + r * 3, 62 + i * 18, 17 + r * 18, SK_NORMAL);
    container_add_player_inventory(c, g->player, 8, 84);
    c->owner = t;
    c->transfer = transfer_dispenser;
    tile_reload(cs, g);
    return container_screen_open(cs);
}

static Screen *open_hopper(Game *g, int x, int y, int z) {
    ContainerScreen *cs = tile_screen(GUI_HOPPER, "textures/gui/container/hopper.png");
    TileExt *t = cs->ext;
    t->per_tile = 5;
    add_tile(t, g, x, y, z);
    set_name(t, g, "container.hopper");
    cs->ysize = 133;
    Container *c = &cs->c;
    for (int i = 0; i < 5; i++) container_add(c, &t->items[i], INV_TILE, i, 44 + i * 18, 20, SK_NORMAL);
    container_add_player_inventory(c, g->player, 8, 51);
    c->owner = t;
    c->transfer = transfer_hopper;
    cs->draw_fg = fg_title_left;
    tile_reload(cs, g);
    return container_screen_open(cs);
}

static Screen *open_shulker(Game *g, int x, int y, int z) {
    ContainerScreen *cs = tile_screen(GUI_SHULKER_BOX, "textures/gui/container/shulker_box.png");
    TileExt *t = cs->ext;
    t->per_tile = 27;
    add_tile(t, g, x, y, z);
    set_name(t, g, "container.shulkerBox");
    cs->ysize = 167;
    Container *c = &cs->c;
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 9; i++) container_add(c, &t->items[i + r * 9], INV_TILE, i + r * 9, 8 + i * 18, 18 + r * 18, SK_SHULKER);
    container_add_player_inventory(c, g->player, 8, 84);
    c->owner = t;
    c->transfer = transfer_shulker;
    cs->draw_fg = fg_title_left;
    tile_reload(cs, g);
    lids_set(cs, 1);
    return container_screen_open(cs);
}

/* ================================================================== brewing stand (screen + persistence; no brewing logic) */
ItemStack gui_transfer_brewing(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int fail;
    if ((n >= 0 && n <= 2) || n == 3 || n == 4) {
        fail = !container_merge(c, s2, 5, 41, 1);
    } else if (slot_is_valid(c, 3, s2)) {
        fail = !container_merge(c, s2, 3, 4, 0);
    } else if ((ret.id == 373 || ret.id == 438 || ret.id == 441 || ret.id == 374) && ret.count == 1) {
        fail = !container_merge(c, s2, 0, 3, 0);
    } else if (ret.id == 377) {
        fail = !container_merge(c, s2, 4, 5, 0);
    } else if (n >= 5 && n < 32) {
        fail = !container_merge(c, s2, 32, 41, 0);
    } else if (n >= 32 && n < 41) {
        fail = !container_merge(c, s2, 5, 32, 0);
    } else {
        fail = !container_merge(c, s2, 5, 41, 0);
    }
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s2);
    c->dirty = 1;
    if (s2->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    return ret;
}

/* ContainerBrewingStand.Potion.onTake: BREWED_POTION trigger */
static void brewing_on_take(Container *c, int index, ItemStack *taken) {
    if (index < 0 || index > 2 || !taken || !taken->tag || !c->g || !c->g->player) return;
    const char *type = nbt_string(taken->tag, "Potion", NULL);
    if (type) adv_trigger_brewed_potion(c->g->player, type);
}

static void brewing_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)mx; (void)my; (void)partial;
    static const int BUBBLES[7] = {29, 24, 20, 16, 11, 6, 0};
    TileExt *t = ext(cs);
    draw_bg_full(cs);
    int fuel = clampi((18 * t->brew_fuel + 20 - 1) / 20, 0, 18);
    if (fuel > 0) gui_draw_tex(cs->left + 60, cs->top + 44, 176, 29, fuel, 4);
    if (t->brew_time > 0) {
        int k = (int)(28.0f * (1.0f - (float)t->brew_time / 400.0f));
        if (k > 0) gui_draw_tex(cs->left + 97, cs->top + 16, 176, 0, 9, k);
        k = BUBBLES[t->brew_time / 2 % 7];
        if (k > 0) gui_draw_tex(cs->left + 63, cs->top + 14 + 29 - k, 185, 29 - k, 12, k);
    }
}

static Screen *open_brewing(Game *g, int x, int y, int z) {
    ContainerScreen *cs = tile_screen(GUI_BREWING_STAND, "textures/gui/container/brewing_stand.png");
    TileExt *t = cs->ext;
    t->per_tile = 5;
    add_tile(t, g, x, y, z);
    set_name(t, g, "container.brewing");
    Container *c = &cs->c;
    container_add(c, &t->items[0], INV_TILE, 0, 56, 51, SK_POTION);
    container_add(c, &t->items[1], INV_TILE, 1, 79, 58, SK_POTION);
    container_add(c, &t->items[2], INV_TILE, 2, 102, 51, SK_POTION);
    container_add(c, &t->items[3], INV_TILE, 3, 79, 17, SK_BREW_INGREDIENT);
    container_add(c, &t->items[4], INV_TILE, 4, 17, 17, SK_BREW_FUEL);
    container_add_player_inventory(c, g->player, 8, 84);
    c->owner = t;
    c->transfer = gui_transfer_brewing;
    c->on_take = brewing_on_take;
    cs->draw_bg = brewing_bg;
    tile_reload(cs, g);
    return container_screen_open(cs);
}

/* ================================================================== entry point */
Screen *screen_container(int kind, int x, int y, int z) {
    Game *g = &g_game;
    if (!g->player || !g->world) return NULL;
    /* EntityPlayerSP.openEditCommandBlock / openEditStructure / displayGuiEditCommandCart open on the client in both
     * single player and multiplayer (gui_command.c); x = entity id for the minecart */
    if (kind == GUI_COMMAND_BLOCK) return screen_command_block(x, y, z);
    if (kind == GUI_STRUCTURE_BLOCK) return screen_structure_block(x, y, z);
    if (kind == GUI_ENTITY_MINECART_COMMAND_BLOCK) return screen_command_block_minecart(x);
    /* multiplayer: the server decides which container opens and owns its contents. The local block / entity
     * activation only sends the interaction; the screen is built by net_gui.c from SPacketOpenWindow. */
    if (net_active()) return NULL;
    switch (kind) {
    case GUI_CHEST: return open_chest(g, x, y, z, 0);
    case GUI_ENDER_CHEST: return open_chest(g, x, y, z, 1);
    case GUI_CRAFTING_TABLE: return open_workbench(g, x, y, z);
    case GUI_FURNACE: return open_furnace(g, x, y, z);
    case GUI_ENCHANTING_TABLE: return screen_enchanting(g, x, y, z);   /* gui_enchant.c */
    case GUI_BREWING_STAND: return open_brewing(g, x, y, z);
    case GUI_BEACON: return screen_beacon(g, x, y, z);
    case GUI_HOPPER: return open_hopper(g, x, y, z);
    case GUI_DISPENSER: return open_dispenser(g, x, y, z);
    case GUI_SHULKER_BOX: return open_shulker(g, x, y, z);
    case GUI_ANVIL: return screen_anvil(g, x, y, z);
    case GUI_ENTITY_MERCHANT: case GUI_ENTITY_HORSE: case GUI_ENTITY_MINECART_CHEST: case GUI_ENTITY_MINECART_HOPPER:
        return screen_entity_container(g, kind, x);   /* gui_entity.c; x = entity id */
    default: return NULL;
    }
}
