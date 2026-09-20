/* tutorial.c - net.minecraft.client.tutorial: Tutorial and its steps (MovementStep, FindTreeStep, PunchTreeStep,
 * OpenInventoryStep, CraftPlanksStep, CompletedTutorialStep) driving TutorialToasts, with the current step persisted
 * as "tutorialStep" in options.txt (Tutorial.setStep saves the options).
 *
 * Hooks (vanilla caller in brackets):
 *   tutorial_update             run_tick while a world is loaded and the game is not paused [Minecraft.runTick]
 *   tutorial_on_mouse_hover     every tick after the ray trace [Minecraft.runTick]
 *   tutorial_handle_movement    after the movement keys are read [EntityPlayerSP.onLivingUpdate]
 *   tutorial_handle_mouse       each frame the mouse turns the in-game view [EntityRenderer.updateCameraAndRender]
 *   tutorial_on_hit_block       clickBlock / onPlayerDamageBlock / resetBlockRemoving [PlayerControllerMP]
 *   tutorial_open_inventory     the inventory key opens GuiInventory [Minecraft.processKeyBinds]
 *   tutorial_handle_set_slot    SPacketSetSlot [NetHandlerPlayClient.handleSetSlot]; in single player the packets the
 *                               integrated server would send are reproduced by tutorial_sp_detect_changes (slot changes
 *                               found by Container.detectAndSendChanges outside a click) and by craft_recompute
 *                               (Container.slotChangedCraftingGrid sends the crafting result).
 * The "punched trees before" / "crafted planks before" checks read the client's StatisticsManager, which is empty until
 * statistics are downloaded (GuiStats); tutorial_client_stats_updated takes that snapshot. */
#include "gui_screens.h"
#include "stats.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define SECT "\xC2\xA7"

int stack_tags_equal(const ItemStack *a, const ItemStack *b);   /* item.c: ItemStack.areItemStackTagsEqual */

enum { ID_PLANKS_ITEM = 5, ID_LOG_ITEM = 17, ID_LEAVES_ITEM = 18, ID_LEAVES2_ITEM = 161, ID_LOG2_ITEM = 162 };

typedef struct {
    int step;                          /* TutorialSteps ordinal */
    int time_waiting;
    /* MovementStep */
    int time_moved, time_looked, moved, turned, move_completed, look_completed;
    int move_toast, look_toast;        /* toast handles, 0 = null */
    /* FindTreeStep / PunchTreeStep / OpenInventoryStep / CraftPlanksStep */
    int toast, reset_count;
} Step;

static struct {
    int active;                        /* Tutorial.tutorialStep != null */
    Step s;
    /* client StatisticsManager values the steps read (0 until statistics were downloaded) */
    int stat_mined_trees, stat_crafted_planks;
    Player *stats_player;              /* the EntityPlayerSP those belong to (a new player starts empty) */
    /* single player: the slots as the client last saw them (Container.inventoryItemStacks) */
    Player *sync_player;
    ItemStack sync[INV_MAIN + INV_ARMOR + 1];
} T;

/* Tutorial.createKeybindComponent: the bound key's name, bold */
static const char *keybind(KeyBindId k, char *buf, size_t n) {
    snprintf(buf, n, SECT "l%s" SECT "r", key_display_name(g_options.keys[k].code));
    return buf;
}

static int game_type(Game *g) { return g->player ? g->player->game_type : -1; }   /* Tutorial.getGameType */

/* ITutorialStep.onStop */
static void step_stop(Step *s) {
    if (s->move_toast) { toasts_tutorial_hide(s->move_toast); s->move_toast = 0; }
    if (s->look_toast) { toasts_tutorial_hide(s->look_toast); s->look_toast = 0; }
    if (s->toast) { toasts_tutorial_hide(s->toast); s->toast = 0; }
}

/* TutorialSteps.create */
static void step_create(Step *s, int step) {
    memset(s, 0, sizeof *s);
    s->step = step >= 0 && step <= TUTORIAL_NONE ? step : TUTORIAL_NONE;
    s->move_completed = s->look_completed = -1;
}

/* Tutorial.setStep: stores and saves the option; a running step is stopped and replaced */
static void set_step(Game *g, int step) {
    g_options.tutorial_step = step;
    gui_save_options(g);
    if (T.active) {
        step_stop(&T.s);
        step_create(&T.s, step);
    }
}

/* InventoryPlayer.hasItemStack(new ItemStack(block)): the item with metadata 0 in the main, armour or offhand slots */
static int has_item_meta0(const Player *p, int id) {
    for (int i = 0; i < INV_MAIN; i++) if (!stack_empty(&p->main[i]) && p->main[i].id == id && p->main[i].damage == 0) return 1;
    for (int i = 0; i < INV_ARMOR; i++) if (!stack_empty(&p->armor[i]) && p->armor[i].id == id && p->armor[i].damage == 0) return 1;
    return !stack_empty(&p->offhand) && p->offhand.id == id && p->offhand.damage == 0;
}

static int is_tree_item(int id) { return id == ID_LOG_ITEM || id == ID_LOG2_ITEM || id == ID_LEAVES_ITEM || id == ID_LEAVES2_ITEM; }

static void movement_update(Game *g, Step *s) {
    ++s->time_waiting;
    if (s->moved) { ++s->time_moved; s->moved = 0; }
    if (s->turned) { ++s->time_looked; s->turned = 0; }
    if (s->move_completed == -1 && s->time_moved > 40) {
        if (s->move_toast) { toasts_tutorial_hide(s->move_toast); s->move_toast = 0; }
        s->move_completed = s->time_waiting;
    }
    if (s->look_completed == -1 && s->time_looked > 40) {
        if (s->look_toast) { toasts_tutorial_hide(s->look_toast); s->look_toast = 0; }
        s->look_completed = s->time_waiting;
    }
    if (s->move_completed != -1 && s->look_completed != -1) {
        /* the rest of MovementStep.update has no effect once both parts are complete */
        set_step(g, game_type(g) == 0 ? TUTORIAL_FIND_TREE : TUTORIAL_NONE);
        return;
    }
    if (s->move_toast) toasts_tutorial_progress(s->move_toast, (float)s->time_moved / 40.0f);
    if (s->look_toast) toasts_tutorial_progress(s->look_toast, (float)s->time_looked / 40.0f);
    if (s->time_waiting >= 100) {
        if (s->move_completed == -1 && !s->move_toast) {
            char a[64], b[64], c[64], d[64], title[256], desc[256];
            snprintf(title, sizeof title, "%s", i18n_fmt("tutorial.move.title", keybind(KB_FORWARD, a, sizeof a),
                     keybind(KB_LEFT, b, sizeof b), keybind(KB_BACK, c, sizeof c), keybind(KB_RIGHT, d, sizeof d)));
            snprintf(desc, sizeof desc, "%s", i18n_fmt("tutorial.move.description", keybind(KB_JUMP, a, sizeof a)));
            s->move_toast = toasts_add_tutorial(TOAST_ICON_MOVEMENT_KEYS, title, desc, 1);
        } else if (s->move_completed != -1 && s->time_waiting - s->move_completed >= 20 && s->look_completed == -1 &&
                   !s->look_toast) {
            s->look_toast = toasts_add_tutorial(TOAST_ICON_MOUSE, i18n("tutorial.look.title"), i18n("tutorial.look.description"), 1);
        }
    }
}

/* FindTreeStep.update / PunchTreeStep.update share the first-tick inventory and statistics check */
static int tree_first_tick(Game *g, int logs_only) {
    Player *p = g->player;
    if (!p) return 0;
    static const int TREE[4] = {ID_LOG_ITEM, ID_LOG2_ITEM, ID_LEAVES_ITEM, ID_LEAVES2_ITEM};
    for (int i = 0; i < (logs_only ? 2 : 4); i++)
        if (has_item_meta0(p, TREE[i])) { set_step(g, TUTORIAL_CRAFT_PLANKS); return 1; }
    if (T.stats_player == p && T.stat_mined_trees > 0) { set_step(g, TUTORIAL_CRAFT_PLANKS); return 1; }   /* hasPunchedTreesPreviously */
    return 0;
}

static void find_tree_update(Game *g, Step *s) {
    ++s->time_waiting;
    if (game_type(g) != 0) { set_step(g, TUTORIAL_NONE); return; }
    if (s->time_waiting == 1 && tree_first_tick(g, 0)) return;
    if (s->time_waiting >= 6000 && !s->toast)
        s->toast = toasts_add_tutorial(TOAST_ICON_TREE, i18n("tutorial.find_tree.title"), i18n("tutorial.find_tree.description"), 0);
}

static void punch_tree_update(Game *g, Step *s) {
    ++s->time_waiting;
    if (game_type(g) != 0) { set_step(g, TUTORIAL_NONE); return; }
    if (s->time_waiting == 1 && tree_first_tick(g, 1)) return;
    if ((s->time_waiting >= 600 || s->reset_count > 3) && !s->toast) {
        char a[64], desc[256];
        snprintf(desc, sizeof desc, "%s", i18n_fmt("tutorial.punch_tree.description", keybind(KB_ATTACK, a, sizeof a)));
        s->toast = toasts_add_tutorial(TOAST_ICON_TREE, i18n("tutorial.punch_tree.title"), desc, 1);
    }
}

static void open_inventory_update(Game *g, Step *s) {
    ++s->time_waiting;
    if (game_type(g) != 0) { set_step(g, TUTORIAL_NONE); return; }
    if (s->time_waiting >= 600 && !s->toast) {
        char a[64], desc[256];
        snprintf(desc, sizeof desc, "%s", i18n_fmt("tutorial.open_inventory.description", keybind(KB_INVENTORY, a, sizeof a)));
        s->toast = toasts_add_tutorial(TOAST_ICON_RECIPE_BOOK, i18n("tutorial.open_inventory.title"), desc, 0);
    }
}

static void craft_planks_update(Game *g, Step *s) {
    ++s->time_waiting;
    if (game_type(g) != 0) { set_step(g, TUTORIAL_NONE); return; }
    if (s->time_waiting == 1 && g->player) {
        if (has_item_meta0(g->player, ID_PLANKS_ITEM)) { set_step(g, TUTORIAL_NONE); return; }
        if (T.stats_player == g->player && T.stat_crafted_planks > 0) { set_step(g, TUTORIAL_NONE); return; }   /* didPlayerCraftedPlanks */
    }
    if (s->time_waiting >= 1200 && !s->toast)
        s->toast = toasts_add_tutorial(TOAST_ICON_WOODEN_PLANKS, i18n("tutorial.craft_planks.title"),
                                       i18n("tutorial.craft_planks.description"), 0);
}

/* Tutorial.update (only called with a world, while not paused); a missing step is created from the option */
void tutorial_update(Game *g) {
    if (!T.active) {
        if (!g->world) return;
        T.active = 1;   /* Tutorial.reload */
        step_create(&T.s, g_options.tutorial_step);
        return;
    }
    if (!g->world) {   /* Tutorial.stop */
        step_stop(&T.s);
        T.active = 0;
        return;
    }
    Step *s = &T.s;
    switch (s->step) {
    case TUTORIAL_MOVEMENT: movement_update(g, s); break;
    case TUTORIAL_FIND_TREE: find_tree_update(g, s); break;
    case TUTORIAL_PUNCH_TREE: punch_tree_update(g, s); break;
    case TUTORIAL_OPEN_INVENTORY: open_inventory_update(g, s); break;
    case TUTORIAL_CRAFT_PLANKS: craft_planks_update(g, s); break;
    default: break;
    }
}

/* MovementStep.handleMovement */
void tutorial_handle_movement(int forward, int back, int left, int right, int jump) {
    if (T.active && T.s.step == TUTORIAL_MOVEMENT && (forward || back || left || right || jump)) T.s.moved = 1;
}

/* MovementStep.handleMouse: MouseHelper.deltaX / deltaY are whole pixels, so any movement counts */
void tutorial_handle_mouse(int dx, int dy) {
    if (T.active && T.s.step == TUTORIAL_MOVEMENT && (fabs((double)dx) > 0.01 || fabs((double)dy) > 0.01)) T.s.turned = 1;
}

/* FindTreeStep.onMouseHover: looking at a log or leaves block */
void tutorial_on_mouse_hover(Game *g) {
    if (!T.active || !g->world || T.s.step != TUTORIAL_FIND_TREE || g->hit.type != HIT_BLOCK) return;
    int id = BS_ID(world_get_state(g->world, g->hit.x, g->hit.y, g->hit.z));
    if (is_tree_item(id)) set_step(g, TUTORIAL_PUNCH_TREE);   /* block ids of logs / leaves equal their item ids */
}

/* PunchTreeStep.onHitBlock (progress: 0 on the first hit, the clamped damage while digging, 1 in creative, -1 reset) */
void tutorial_on_hit_block(World *w, int x, int y, int z, BState state, float progress) {
    (void)w; (void)x; (void)y; (void)z;
    if (!T.active || T.s.step != TUTORIAL_PUNCH_TREE) return;
    Step *s = &T.s;
    int id = BS_ID(state);
    int log = id == ID_LOG_ITEM || id == ID_LOG2_ITEM;
    if (log && progress > 0.0f) {
        if (s->toast) toasts_tutorial_progress(s->toast, progress);
        if (progress >= 1.0f) set_step(&g_game, TUTORIAL_OPEN_INVENTORY);
    } else if (s->toast) {
        toasts_tutorial_progress(s->toast, 0.0f);
    } else if (log) {
        ++s->reset_count;
    }
}

/* OpenInventoryStep.openInventory */
void tutorial_open_inventory(void) {
    if (T.active && T.s.step == TUTORIAL_OPEN_INVENTORY) set_step(&g_game, TUTORIAL_CRAFT_PLANKS);
}

/* ITutorialStep.handleSetSlot of FindTreeStep (logs and leaves), PunchTreeStep (logs) and CraftPlanksStep (planks):
 * the item alone counts, any metadata */
void tutorial_handle_set_slot(const ItemStack *st) {
    if (!T.active || !st || stack_empty(st)) return;
    int id = st->id;
    switch (T.s.step) {
    case TUTORIAL_FIND_TREE: if (is_tree_item(id)) set_step(&g_game, TUTORIAL_CRAFT_PLANKS); break;
    case TUTORIAL_PUNCH_TREE: if (id == ID_LOG_ITEM || id == ID_LOG2_ITEM) set_step(&g_game, TUTORIAL_CRAFT_PLANKS); break;
    case TUTORIAL_CRAFT_PLANKS: if (id == ID_PLANKS_ITEM) set_step(&g_game, TUTORIAL_NONE); break;
    default: break;
    }
}

/* the client StatisticsManager after SPacketStatistics: StatList.getBlockStats(log / log2 / leaves / leaves2) and
 * StatList.getCraftStats(planks) */
void tutorial_client_stats_updated(void) {
    T.stat_mined_trees = stat_get("stat.mineBlock.minecraft.log") > 0 || stat_get("stat.mineBlock.minecraft.log2") > 0 ||
                         stat_get("stat.mineBlock.minecraft.leaves") > 0 || stat_get("stat.mineBlock.minecraft.leaves2") > 0;
    T.stat_crafted_planks = stat_get("stat.craftItem.minecraft.planks");
    T.stats_player = g_game.player;   /* a new EntityPlayerSP starts with an empty StatisticsManager */
}

int tutorial_current_step(void) { return T.active ? T.s.step : -1; }

void tutorial_set_step(int step) { set_step(&g_game, step); }

/* ------------------------------------------------------------------ single player SPacketSetSlot */
static ItemStack *sync_slot(Player *p, int i) {
    return i < INV_MAIN ? &p->main[i] : i < INV_MAIN + INV_ARMOR ? &p->armor[i - INV_MAIN] : &p->offhand;
}

static int same_stack(const ItemStack *a, const ItemStack *b) {   /* ItemStack.areItemStacksEqual */
    if (stack_empty(a) || stack_empty(b)) return stack_empty(a) && stack_empty(b);
    return a->id == b->id && a->count == b->count && a->damage == b->damage && stack_tags_equal(a, b);
}

/* Container.detectAndSendChanges with isChangingQuantityOnly set (a click): remember the slots, send nothing */
void tutorial_sp_resync(Player *p) {
    if (!p) return;
    for (int i = 0; i < INV_MAIN + INV_ARMOR + 1; i++) {
        stack_free(&T.sync[i]);
        T.sync[i] = stack_copy(sync_slot(p, i));
    }
    T.sync_player = p;
}

/* Container.detectAndSendChanges from the integrated server's player tick: every changed slot is an SPacketSetSlot */
void tutorial_sp_detect_changes(Player *p) {
    if (!p) return;
    if (T.sync_player != p) { tutorial_sp_resync(p); return; }   /* a new player: SPacketWindowItems, not SetSlot */
    for (int i = 0; i < INV_MAIN + INV_ARMOR + 1; i++) {
        const ItemStack *cur = sync_slot(p, i);
        if (same_stack(cur, &T.sync[i])) continue;
        stack_free(&T.sync[i]);
        T.sync[i] = stack_copy(cur);
        tutorial_handle_set_slot(cur);
    }
}
