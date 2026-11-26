/* gui_container.h - GuiContainer (net.minecraft.client.gui.inventory): the screen over a Container (container.h),
 * shared by gui_inventory.c (GuiInventory, GuiContainerCreative, the GuiContainer code itself), gui_containers.c (a
 * mod's screen), net_gui.c (the server's windows), gui_enchant.c and gui_recipebook.c. */
#ifndef SC_GUI_CONTAINER_H
#define SC_GUI_CONTAINER_H

#include "gui.h"
#include "container.h"

/* ---- GuiContainer ---- */
typedef struct ContainerScreen ContainerScreen;
struct ContainerScreen {
    Container c;
    int kind;
    int xsize, ysize, left, top;
    int hovered;
    int drag_splitting, drag_button, drag_limit, drag_remnant, ignore_mouse_up;
    int split_slots[MAX_SLOTS], split_count;
    double last_click_time;
    int last_click_slot, last_click_button, double_click;
    ItemStack shift_clicked;
    int event_button, last_mx, last_my;
    /* GuiInventory.buttonClicked: its recipe button was pressed - the release that follows is not the slots' */
    int book_button_clicked;
    const char *texture;
    void (*draw_bg)(ContainerScreen *cs, Game *g, int mx, int my, float partial);
    void (*draw_fg)(ContainerScreen *cs, Game *g, int mx, int my);
    /* after the slots, the foreground and the held item, in screen coordinates: what a GuiContainer subclass draws
     * in its own drawScreen after super.drawScreen (a Forge mod's text field, its tooltips) */
    void (*draw_post)(ContainerScreen *cs, Game *g, int mx, int my, float partial);
    /* [luasys] a subclass's own renderHoveredToolTip: 1 when it drew the hovered slot's tooltip itself (or chose to
     * draw none), 0 for vanilla's (cs_render_hovered_tooltip); NULL: vanilla's */
    int  (*hovered_tooltip)(ContainerScreen *cs, Game *g, int mx, int my);
    void (*handle_click)(ContainerScreen *cs, Game *g, int slot, int button, int type);
    void (*on_close)(ContainerScreen *cs, Game *g);
    void (*after_click)(ContainerScreen *cs, Game *g);        /* a click changed a slot (a mod screen's on_click) */
    int  (*clicked_outside)(ContainerScreen *cs, int mx, int my);
    int  (*on_tick)(ContainerScreen *cs, Game *g);            /* return 1 if the screen was replaced/closed */
    void (*layout)(ContainerScreen *cs, Game *g);            /* initGui extra (after guiLeft/guiTop) */
    /* --- recipe book agent: first refusal on input, so GuiRecipeBook can swallow clicks and typing --- */
    int  (*pre_click)(ContainerScreen *cs, Game *g, int mx, int my, int button);   /* 1 = consumed */
    int  (*pre_key)(ContainerScreen *cs, Game *g, int key, uint32_t chr);          /* 1 = consumed */
    void *ext;
    /* [forgegui2] GuiInventory / GuiCrafting's recipeButton (GuiButtonImage id 10), in the screen's buttonList */
    Button book_button;
};

extern const ScreenClass CONTAINER_SCREEN_CLASS;

/* ---- a Forge mod's screen (net_gui.c): the engine draws and clicks the slots, the mod's GuiScreen - reached
 * through these, which the Forge layer installs (src/forge/forge_bridge.c, slopcraft.forge.Guis) - draws the rest
 * and takes the clicks that are not on a slot. All NULL without the Forge layer. ---- */
typedef struct NetForgeGuiHooks {
    void (*draw)(int handle, int layer, int mx, int my, float partial);   /* 0 background + buttons, 1 foreground,
                                                                           * 2 the rest of the mod's drawScreen */
    int  (*mouse)(int handle, int x, int y, int button, int down);       /* 1: the mod's screen took the click */
    int  (*key)(int handle, uint32_t chr, int key);   /* 1: the mod's screen took the key (a text field) */
    void (*tick)(int handle);
    void (*resize)(int handle, int width, int height);
    void (*closed)(int handle);
    void (*drag)(int handle, int x, int y, int button);   /* the pointer moved with a button held */
    void (*wheel)(int handle, int x, int y, int notches);
    int  (*pauses)(int handle);                            /* doesGuiPauseGame */
    /* the client Container's slot now holds st (NetHandlerPlayClient.handleSetSlot / handleWindowItems:
     * Container.putStackInSlot), so the mod's screen draws from it what the window shows */
    void (*slot)(int handle, int index, const ItemStack *st);
    /* the client Container's own rules for its slot (vanilla's client predicts a click with them): op 0
     * Slot.isItemValid(st), 1 getSlotStackLimit, 2 canTakeStack(player) */
    int  (*slot_rule)(int handle, int index, int op, const ItemStack *st);
    /* [luagui] the client Container's transferStackInSlot for the shift-click's prediction (1 and *ret, a copy, when
     * it ran; 0: the default rule) - a Lua container's (mod_lua_gui.c), NULL in the Forge layer's set */
    int  (*transfer)(int handle, Container *c, int index, ItemStack *ret);
    /* [luasys] GuiContainer.renderHoveredToolTip of the mod's subclass: the slot under the pointer (index into the
     * container, -1 none) and its stack; 1 when the mod's tooltip replaced vanilla's - a Lua container's, NULL in the
     * Forge layer's set */
    int  (*tooltip)(int handle, int index, const ItemStack *st, int mx, int my);
} NetForgeGuiHooks;
extern NetForgeGuiHooks g_net_forge_gui_hooks;
/* slots: n triples (code, x, y), code as g_net.window_layout */
Screen *net_gui_forge_container(Game *g, int window_id, int handle, int xsize, int ysize, const int *slots, int n);
/* r4: the crafting table screen over a ContainerWorkbench the client made itself (no server window): net_gui.c */
Screen *net_gui_local_window(Game *g, int window_id, const char *type, const char *title);
Screen *net_gui_forge_screen(Game *g, int handle);
/* [luagui] the same two with the screen's own hooks (each screen keeps its set; the two above use
 * g_net_forge_gui_hooks): the Lua API's container screens and screens (mod_lua_gui.c) */
Screen *net_gui_forge_container_hooks(Game *g, int window_id, int handle, int xsize, int ysize, const int *slots, int n,
                                      const NetForgeGuiHooks *hooks);
Screen *net_gui_forge_screen_hooks(Game *g, int handle, const NetForgeGuiHooks *hooks);
/* vanilla's GuiContainer class for a container screen the engine shows (GuiInventory, GuiChest, GuiFurnace ...),
 * with geom = {guiLeft, guiTop, xSize, ySize}; NULL for any other screen, a Forge mod's own included */
const char *net_gui_vanilla_container(const Screen *s, int geom[4]);
ContainerScreen *container_screen_alloc(int kind);
Screen *container_screen_open(ContainerScreen *cs);
void cs_init(Screen *s, Game *g);
void cs_draw(Screen *s, Game *g, int mx, int my, float partial);     /* drawDefaultBackground + GuiContainer.drawScreen + tooltip */
void cs_draw_container(ContainerScreen *cs, Game *g, int mx, int my, float partial); /* GuiContainer.drawScreen only */
void cs_tick(Screen *s, Game *g);
void cs_key(Screen *s, Game *g, int key, uint32_t chr);
void cs_mouse_down(Screen *s, Game *g, int x, int y, int button);
void cs_mouse_up(Screen *s, Game *g, int x, int y, int button);
void cs_mouse_drag(Screen *s, Game *g, int x, int y, int button);
void cs_closed(Screen *s, Game *g);   /* [forgegui5] onGuiClosed: game.h ScreenClass.closed */
void cs_close(Screen *s, Game *g);
int  cs_slot_at(ContainerScreen *cs, int mx, int my);
int  cs_point_in_region(ContainerScreen *cs, int x, int y, int w, int h, int mx, int my);
void cs_default_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type);
void cs_render_hovered_tooltip(ContainerScreen *cs, Game *g, int mx, int my);
void cs_draw_label(const char *s, int x, int y);                     /* fontRenderer.drawString(..., 0x404040) */
void cs_track_mouse_motion(ContainerScreen *cs, Game *g, int mx, int my);

/* ---- recipe book agent: GuiRecipeBook inside a crafting GuiContainer (gui_recipebook.c) ---- */
typedef struct RecipeBook RecipeBook;
RecipeBook *recipe_book_create(CraftState *craft);           /* the crafting grid the book fills */
void recipe_book_free(RecipeBook *rb);
/* GuiContainer.initGui: returns the guiLeft the window should use (updateScreenPosition) */
int  recipe_book_layout(RecipeBook *rb, ContainerScreen *cs, Game *g, int screen_w, int screen_h);
int  recipe_book_visible(const RecipeBook *rb);
/* the open screen's book: {visible, xOffset, width, height, tabs}, as GuiRecipeBook holds them; 0 for none */
int  recipe_book_state(int out[5]);
void recipe_book_toggle(RecipeBook *rb, ContainerScreen *cs, Game *g);
int  recipe_book_narrow(const RecipeBook *rb);               /* widthTooNarrow: the book covers the window */
void recipe_book_draw(RecipeBook *rb, ContainerScreen *cs, Game *g, int mx, int my);          /* panel + buttons */
void recipe_book_draw_ghost(RecipeBook *rb, ContainerScreen *cs, Game *g);                    /* over the slots */
void recipe_book_draw_tooltip(RecipeBook *rb, ContainerScreen *cs, Game *g, int mx, int my);
/* GuiRecipeBook.mouseClicked: 1 when it took the press (GuiInventory / GuiCrafting return before super.mouseClicked),
 * [forgegui4] 2 for a press on the open panel's background (vanilla's false: the buttons get it, the slots do not),
 * else 0 */
int  recipe_book_mouse_down(RecipeBook *rb, ContainerScreen *cs, Game *g, int mx, int my, int button);
int  recipe_book_key(RecipeBook *rb, ContainerScreen *cs, Game *g, int key, uint32_t chr);
void recipe_book_tick(RecipeBook *rb, ContainerScreen *cs, Game *g);
/* GuiRecipeBook.slotClicked(slot) from a crafting screen's handleMouseClick, for a click on a slot (slot >= 0): one
 * numbered up to 9 drops the ghost recipe (and the stacked contents are counted again) */
void recipe_book_slot_clicked(RecipeBook *rb, int slot);
void recipe_book_server_ghost(int recipe);   /* SPacketPlaceGhostRecipe: ghost recipe of the open crafting screen */
int  recipe_book_ghost(void);                /* the open crafting screen's ghost recipe, -1 for none */

/* [forgegui2] the recipeButton as a button of the screen's buttonList (a mod moves, hides or removes it): made by the
 * screen's initGui (its layout hook) at x, y; drawn (GuiButtonImage.drawButton: u, v, v + 19 hovered); pressed -
 * [forgegui4] mouseClicked's loop over buttonList: the button, then the mods' (game.c screen_buttons_click), each the
 * press is on handed to the screen's actionPerformed (act: it toggles the book for id 10 and puts the button at x, y
 * again, setPosition) - 1 when the press is on it, 2 when the screen is no longer up, else 0 */
void cs_book_button_init(ContainerScreen *cs, int x, int y);
void cs_book_button_draw(ContainerScreen *cs, const char *texture, int u, int v, int mx, int my);
int  cs_book_button_press(ContainerScreen *cs, int mx, int my, int button, ScreenAction act);
/* RecipeBookClient grouping and GuiRecipeOverlay state, for tests */
int  recipe_book_list_count(void);                           /* RecipeLists over all tabs */
int  recipe_book_list_size(int list);                        /* recipes in one RecipeList */
int  recipe_book_list_of(int recipe);                        /* the RecipeList holding a recipe index, -1 none */

/* ---- misc ---- */
void gui_draw_item_with_text(const ItemStack *st, int x, int y, const char *text);
void gui_draw_atlas_sprite(const char *sprite_name, int x, int y);   /* 16x16 atlas sprite (empty armor slot icons) */

/* gui_containers.c */
Screen *screen_mod_container(Game *g, int index);
void gui_chest_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial);   /* GuiChest's generic_54, any rows */

/* gui_inventory.c */
ItemStack *inventory_craft_slot(int slot);   /* the ContainerPlayer's result and 2x2 grid */
void inventory_craft_reset(void);
/* GuiInventory.drawEntityOnScreen for any entity (the horse screen) */
void draw_entity_on_screen(Game *g, Entity *e, int x, int y, int scale, float mouse_x, float mouse_y);

/* net_gui.c: the open GuiRepair's name field (tests) */
TextField *net_gui_anvil_field(void);

#endif
