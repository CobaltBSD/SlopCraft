/* gui_containers.c - the container screens the client opens itself: a mod's screen over storage the mod layer owns
 * (mods.h ModGuiDef), and the entry point of g_client_hooks.open_container for the local player, which opens the
 * command block, structure block and command minecart editors (gui_command.c). Every block and entity container is
 * the server's window, single player included (it plays over the loopback connection): net_gui.c shows those. */
#include "gui_container.h"
#include "textures.h"
#include "mods.h"          /* ModGuiDef: the types only, reached through hooks (see below) */
#include <stdlib.h>
#include <string.h>

/* a mod screen (mods.h): GUI_MOD_FIRST + the screen's index in the mod registry */
enum { GUI_MOD_FIRST = 200 };

/* GuiChest's background: vanilla's generic_54 drawn in two pieces, for any row count (ysize = 114 + rows * 18) */
void gui_chest_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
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
    cs->draw_bg = gui_chest_bg;           /* generic_54 is drawn in two pieces for any row count */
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

/* ================================================================== entry point
 * A block or an entity opens a container through player_open_container (glue.c) and g_client_hooks.open_container,
 * which game.c points here for the local player. The containers are not opened here: the integrated server serves
 * single player over its loopback connection like any other, so the activation only sends the interaction and the
 * server's SPacketOpenWindow brings the window (net_gui.c). What vanilla opens on the client itself are the editors:
 * EntityPlayerSP.openEditCommandBlock / openEditStructure / displayGuiEditCommandCart (gui_command.c; x = the
 * minecart's entity id). */
Screen *screen_container(int kind, int x, int y, int z) {
    Game *g = &g_game;
    if (!g->player || !g->world) return NULL;
    if (kind == GUI_COMMAND_BLOCK) return screen_command_block(x, y, z);
    if (kind == GUI_STRUCTURE_BLOCK) return screen_structure_block(x, y, z);
    if (kind == GUI_ENTITY_MINECART_COMMAND_BLOCK) return screen_command_block_minecart(x);
    return NULL;
}
