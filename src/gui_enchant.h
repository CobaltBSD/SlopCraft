/* gui_enchant.h - the screens of the enchanting table, the anvil and the beacon: GuiEnchantment's book and offers,
 * GuiRepair's drawing and GuiBeacon's buttons, which net_gui.c shows over the server's windows. Implemented in
 * gui_enchant.c. The enchanting logic itself is enchant.h, included here for the files that reach it through this
 * header. */
#ifndef SC_GUI_ENCHANT_H
#define SC_GUI_ENCHANT_H

#include "gui.h"
#include "enchant.h"

/* ---- GuiBeacon's buttons (the tile's fields: levels, primary, secondary potion ids) ---- */
enum { BEACON_BTN_CONFIRM, BEACON_BTN_CANCEL, BEACON_BTN_POWER };
/* [forgegui3] each a GuiButton of the screen's buttonList, as vanilla's are (ConfirmButton -1, CancelButton -2, the
 * PowerButtons 100 on, at the screen's guiLeft / guiTop): the mods see, move, hide and remove them (game.h
 * screen_button_ref / screen_button_add) */
typedef struct { Button b; int kind, effect, tier, selected, u, v; } BeaconButton;
typedef struct {
    int levels, primary, secondary;   /* TileEntityBeacon fields 0, 1, 2 (-1 levels: not known yet) */
    BeaconButton btn[12];
    int nbtn, built;                  /* !buttonsNotDrawn */
    int left, top;                    /* guiLeft, guiTop as initGui had them */
} BeaconView;
struct ContainerScreen;
void beacon_view_init(BeaconView *v, int left, int top);                   /* initGui: confirm and cancel */
void beacon_view_tick(BeaconView *v, int has_payment);                     /* updateScreen: the powers, once */
void beacon_view_draw_bg(const BeaconView *v, struct ContainerScreen *cs, int mx, int my);
void beacon_view_draw_fg(const BeaconView *v, struct ContainerScreen *cs, Game *g, int mx, int my);
/* GuiScreen.mouseClicked's loop for a left click (ActionPerformedEvent, the mods' buttons after the beacon's) and
 * actionPerformed with each button it leaves ([forgegui4] every one the press is on): BEACON_BTN_CONFIRM / _CANCEL (by
 * id, -1 / -2), BEACON_BTN_POWER after a power was chosen (the fields are set and the buttons rebuilt:
 * buttonList.clear(), initGui, updateScreen), each handed to acted (the screen's part of actionPerformed: closing,
 * paying) as it happens. The last of them, -1 for none. */
int  beacon_view_click(BeaconView *v, int mx, int my, int has_payment, void (*acted)(Screen *s, Game *g, int what));

/* ---- GuiEnchantment's drawing (the container's levels, clues and xp seed; the book) ---- */
typedef struct EnchantView {
    int levels[3], clue[3], world_clue[3], xp_seed;   /* ContainerEnchantment's client fields */
    JRandom rand;                                     /* GuiEnchantment.random (the book's page turns) */
    int ticks;
    float flip, oflip, flip_t, flip_a, open, oopen;
    ItemStack last;
} EnchantView;
void ench_view_init(EnchantView *v);
void ench_view_free(EnchantView *v);
void ench_view_tick(EnchantView *v, const ItemStack *item);                       /* tickBook */
void ench_view_draw_bg(EnchantView *v, struct ContainerScreen *cs, Game *g, int mx, int my, float partial, int lapis);
void ench_view_draw_tooltip(const EnchantView *v, struct ContainerScreen *cs, Game *g, int mx, int my, int lapis);
int  ench_view_row_at(struct ContainerScreen *cs, int mx, int my);              /* the offer under the mouse, -1 */
/* ContainerEnchantment.enchantItem's checks (all a client makes before sending the click) */
int  ench_view_can_enchant(const EnchantView *v, Player *p, const ItemStack *item, const ItemStack *lapis, int row);

/* ---- GuiRepair's drawing ---- */
void anvil_view_draw_bg(struct ContainerScreen *cs, const ItemStack *left, const ItemStack *right, const ItemStack *out);
/* the title and, for a cost above 0, "Enchantment Cost: n" / "Too Expensive!" in green or red */
void anvil_view_draw_fg(struct ContainerScreen *cs, Game *g, int max_cost, const ItemStack *out, int can_take);
void anvil_view_draw_field(TextField *t);   /* the unbordered name field in white */

#endif
