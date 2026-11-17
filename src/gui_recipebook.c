/* gui_recipebook.c - GuiRecipeBook (+ RecipeBookPage, RecipeList, GuiButtonRecipe, GuiButtonRecipeTab, GhostRecipe,
 * GuiRecipeOverlay) of Minecraft 1.12.2: the recipe panel that slides out of the survival inventory and the crafting
 * table screen.
 *
 * Recipes are grouped like RecipeBookClient: per tab (by the result's creative tab), recipes that share a "group" in
 * their JSON form one RecipeList (one button that cycles through its recipes every 30 partial ticks), every other
 * recipe is a list of its own. Right-clicking a button with more than one option opens GuiRecipeOverlay, the popup
 * with one small button per recipe (craftable ones first) showing the ingredients at 0.42 scale.
 *
 * The book is the player's RecipeBook (advancements.c: the server's RecipeBookServer, sent over the connection):
 * what it has unlocked, its open / craftable-filter settings and its new recipes, which make their button - and the
 * tab they are on - pulse. Placing a recipe is CPacketPlaceRecipe on a server; in single player the grid is filled
 * (or the ghost shown) here, as the integrated server would. */
#include "gui_container.h"
#include "gui_screens.h"
#include "crafting.h"
#include "textures.h"
#include "assets.h"
#include "advancements.h"
#include "net.h"
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

int stack_tags_equal(const ItemStack *a, const ItemStack *b);   /* item.c: ItemStack.areItemStackTagsEqual */

#define RB_TEX "textures/gui/recipe_book.png"
#define RB_W 147
#define RB_H 166
#define RB_PER_PAGE 20

/* ---------------------------------------------------------------- tabs (CreativeTabs used by the crafting book) */
enum { TAB_SEARCH, TAB_BUILDING, TAB_REDSTONE, TAB_EQUIPMENT, TAB_MISC, RB_TAB_COUNT };

static const int TAB_ICON1[RB_TAB_COUNT] = {345, 45, 331, 258, 327};   /* compass, bricks, redstone, iron axe, lava bucket */
static const int TAB_ICON2[RB_TAB_COUNT] = {0, 0, 0, 283, 260};        /* golden sword, apple (two-icon tabs) */

/* RecipeBookClient.getItemStackTab: by the result item's creative tab - building blocks, redstone, tools and
 * combat (both "equipment") have tabs of their own, everything else is "misc" */
static int recipe_tab_of(int id, int damage) {
    (void)damage;
    switch (gui_item_creative_tab(id)) {
    case 0: return TAB_BUILDING;      /* CreativeTabs.BUILDING_BLOCKS */
    case 2: return TAB_REDSTONE;      /* REDSTONE */
    case 8: case 9: return TAB_EQUIPMENT;   /* TOOLS, COMBAT */
    default: return TAB_MISC;
    }
}

/* ---------------------------------------------------------------- RecipeList (RecipeBookClient.RECIPES_BY_TAB) */
typedef struct {
    int tab;
    char group[64];
    int *recipes;
    int n, cap;
    int single_result;         /* hasSingleResultItem */
} RList;

static RList *g_lists;
static int g_list_count, g_list_cap, g_lists_built;

static void rlist_add(RList *l, int recipe) {   /* RecipeList.add */
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->recipes = xrealloc(l->recipes, sizeof(int) * (size_t)l->cap);
    }
    l->recipes[l->n++] = recipe;
    if (l->single_result && l->n > 1) {
        ItemStack a, b;
        crafting_recipe_result(l->recipes[0], &a);
        crafting_recipe_result(recipe, &b);
        l->single_result = a.id == b.id && a.damage == b.damage && stack_tags_equal(&a, &b);
        stack_free(&a);
        stack_free(&b);
    }
}

/* IRecipe.getGroup: the "group" of the recipe JSON */
static void recipe_group(int recipe, char *out, size_t n) {
    out[0] = 0;
    uint8_t *txt = assets_load("minecraft", crafting_recipe_name(recipe), NULL);
    if (!txt) return;
    JVal *root = json_parse((const char *)txt);
    free(txt);
    if (root) snprintf(out, n, "%s", json_str(root, "group", ""));
    json_free(root);
}

static void build_lists(void) {
    if (g_lists_built) return;
    g_lists_built = 1;
    int total = crafting_recipe_count();
    for (int i = 0; i < total; i++) {
        ItemStack out;
        if (!crafting_recipe_result(i, &out) || stack_empty(&out)) { stack_free(&out); continue; }   /* isDynamic */
        int tab = recipe_tab_of(out.id, out.damage);
        stack_free(&out);
        char group[64];
        recipe_group(i, group, sizeof group);
        RList *l = NULL;
        if (group[0])
            for (int k = 0; k < g_list_count && !l; k++)
                if (g_lists[k].tab == tab && !strcmp(g_lists[k].group, group)) l = &g_lists[k];
        if (!l) {
            if (g_list_count == g_list_cap) {
                g_list_cap = g_list_cap ? g_list_cap * 2 : 256;
                g_lists = xrealloc(g_lists, sizeof(RList) * (size_t)g_list_cap);
            }
            l = &g_lists[g_list_count++];
            memset(l, 0, sizeof *l);
            l->tab = tab;
            snprintf(l->group, sizeof l->group, "%s", group);
            l->single_result = 1;
        }
        rlist_add(l, i);
    }
}

/* ---------------------------------------------------------------- recipe book state */
/* per-recipe state (RecipeList.inBook / canFit / craftable bit sets). Like vanilla's RecipeList objects these are
 * shared by every book and only the lists of the tab being shown are brought up to date (updateCollections), so the
 * other tabs' visibility and pulse go by what they were when last computed */
enum { RF_IN_BOOK = 1, RF_CAN_FIT = 2, RF_CRAFTABLE = 4 };
static unsigned char *g_rflags;
static int g_rflags_cap;

#define RIH_MAX 64
typedef struct { int key[RIH_MAX], val[RIH_MAX], n; } Rih;   /* RecipeItemHelper.itemToCount */

#define OV_MAX 64
struct RecipeBook {
    CraftState *craft;
    int visible, filtering, narrow;
    int x, y;                  /* panel top left */
    int tab, page, total_pages;
    TextField search;
    int *list;                 /* indices into g_lists shown for the current tab / search / filter */
    int count, cap;
    int hovered;               /* index into list, or -1 */
    int ghost;                 /* recipe index of the ghost recipe, or -1 */
    int dirty;
    float time;                /* GuiButtonRecipe.time (all buttons advance together) */
    float anim[RB_PER_PAGE];   /* GuiButtonRecipe.animationTime of the buttons of the current page */
    /* GuiButtonRecipeTab: visible, y, stateTriggered (drawn selected) and animationTime of each tab */
    int tab_visible[RB_TAB_COUNT], tab_y[RB_TAB_COUNT], tab_triggered[RB_TAB_COUNT];
    float tab_anim[RB_TAB_COUNT];
    int init_pending;          /* initVisuals is due (the screen was laid out or the book toggled) */
    int recipes_updated;       /* recipesUpdated is due (the recipe book changed) */
    Rih stacked;               /* stackedContents: refilled when the inventory changes or a grid slot is clicked */
    int refill;
    uint32_t inv_sig;
    /* GuiRecipeOverlay */
    int ov_visible, ov_x, ov_y, ov_list, ov_n, ov_craftable_n;
    int ov_recipes[OV_MAX];
    float ov_time;
    int screen_w, screen_h;    /* GuiRecipeBook.width / height: the screen it was laid out in */
};

/* ---- RecipeItemHelper ----
 * The stacks at hand as packed item -> count (Item id << 16 | metadata when the item has subtypes), and
 * RecipePicker: a recipe's ingredients matched to them as a bipartite matching, by augmenting paths over a bit set,
 * written as vanilla writes it. That includes how tryPick gives back what it took: when it is not asked for the
 * stacks, a shaped recipe's empty cells are counted as ingredients there, so the later ingredients' bits are read at
 * shifted places and some counts come back larger than they were - the same helper then believes in more items, as
 * vanilla's does, for as long as it is kept. */
static int rih_get(const Rih *h, int k) {
    for (int i = 0; i < h->n; i++) if (h->key[i] == k) return h->val[i];
    return 0;
}

static void rih_put(Rih *h, int k, int v) {
    for (int i = 0; i < h->n; i++) if (h->key[i] == k) { h->val[i] = v; return; }
    if (h->n < RIH_MAX) { h->key[h->n] = k; h->val[h->n] = v; h->n++; }
}

static int rih_pack(const ItemStack *st) {   /* RecipeItemHelper.pack */
    const Item *it = item_by_id(st->id);
    int meta = it && it->cls->has_subtypes(it) ? st->damage : 0;
    return st->id << 16 | (meta & 0xFFFF);
}

static int stack_damaged(const ItemStack *st) {   /* ItemStack.isItemDamaged */
    const Item *it = item_by_id(st->id);
    return it && it->max_damage > 0 && !(st->tag && nbt_int(st->tag, "Unbreakable", 0)) && st->damage > 0;
}

static int stack_enchanted(const ItemStack *st) {   /* ItemStack.isItemEnchanted */
    const Nbt *l = st->tag ? nbt_get(st->tag, "ench") : NULL;
    return l && l->type == TAG_LIST && l->count > 0;
}

static int stack_named(const ItemStack *st) {   /* ItemStack.hasDisplayName */
    const Nbt *d = st->tag ? nbt_get(st->tag, "display") : NULL;
    return d && nbt_get(d, "Name") != NULL;
}

static void rih_account(Rih *h, const ItemStack *st) {   /* accountStack */
    if (stack_empty(st) || stack_damaged(st) || stack_enchanted(st) || stack_named(st)) return;
    int k = rih_pack(st);
    rih_put(h, k, rih_get(h, k) + st->count);
}

/* InventoryPlayer.fillStackedContents(helper, false): the main inventory, then InventoryCrafting's */
static void rih_fill(Rih *h, Player *p, CraftState *craft) {
    h->n = 0;
    for (int i = 0; i < INV_MAIN; i++) rih_account(h, &p->main[i]);
    if (craft) for (int i = 0; i < craft->w * craft->h; i++) rih_account(h, &craft->grid[i]);
}

#define PK_ING 9
#define PK_OPTS 128
#define PK_POSS 256
typedef struct {
    Rih *h;
    int recipe, slots;                 /* recipe.getIngredients().size() */
    int empty[PK_ING];                 /* Ingredient.EMPTY cells */
    int ic;                            /* ingredientCount: the others */
    int ing_n[PK_ING], ing[PK_ING][PK_OPTS];   /* getValidItemStacksPacked of each, sorted */
    int pc, poss[PK_POSS];             /* possessedIngredientStacks */
    unsigned char *data;               /* the BitSet, a byte a bit; reads past what vanilla allocated are 0 */
    int data_n;
    int path[2 * (PK_ING + PK_POSS) + 2], path_n;
} Picker;

static int int_cmp(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return x < y ? -1 : x > y; }

static int packed_contains(const int *list, int n, int v) {
    for (int i = 0; i < n; i++) if (list[i] == v) return 1;
    return 0;
}

static int pk_index(const Picker *k, int item_side, int n, int n2) {   /* getIndex */
    int n3 = item_side ? n * k->ic + n2 : n2 * k->ic + n;
    return k->ic + k->pc + k->ic + 2 * n3;
}
static int pk_get(const Picker *k, int i) { return i >= 0 && i < k->data_n ? k->data[i] : 0; }
static void pk_set(Picker *k, int i, int v) { if (i >= 0 && i < k->data_n) k->data[i] = (unsigned char)v; }
static int pk_satisfied(const Picker *k, int n) { return pk_get(k, k->ic + k->pc + n); }
static int pk_connection(const Picker *k, int bl, int n, int n2) { return pk_get(k, pk_index(k, bl, n, n2)); }
static int pk_residual(const Picker *k, int bl, int n, int n2) { return bl != pk_get(k, 1 + pk_index(k, bl, n, n2)); }
static void pk_toggle_residual(Picker *k, int bl, int n, int n2) { int i = 1 + pk_index(k, bl, n, n2); pk_set(k, i, !pk_get(k, i)); }
static int pk_visited_index(const Picker *k, int bl, int n) { return (bl ? 0 : k->ic) + n; }
static void pk_visit(Picker *k, int bl, int n) { pk_set(k, pk_visited_index(k, bl, n), 1); k->path[k->path_n++] = n; }

static void pk_init(Picker *k, Rih *h, int recipe) {
    memset(k, 0, sizeof *k);
    k->h = h;
    k->recipe = recipe;
    k->slots = crafting_recipe_ingredient_count(recipe);
    if (k->slots > PK_ING) k->slots = PK_ING;
    int all[PK_ING * PK_OPTS], all_n = 0;
    for (int s = 0; s < k->slots; s++) {
        int options = crafting_recipe_ingredient(recipe, s, 0, NULL);
        if (options <= 0) { k->empty[s] = 1; continue; }
        int *list = k->ing[k->ic], n = 0;
        for (int o = 0; o < options && n < PK_OPTS; o++) {
            ItemStack st;
            crafting_recipe_ingredient(recipe, s, o, &st);
            const Item *it = item_by_id(st.id);
            if (crafting_recipe_ingredient_wildcard(recipe, s, o) && it && it->cls->has_subtypes(it)) {
                int subs[64];
                int m = gui_item_sub_damages(st.id, subs, 64);
                for (int q = 0; q < m && n < PK_OPTS; q++) list[n++] = st.id << 16 | (subs[q] & 0xFFFF);
            } else {
                list[n++] = rih_pack(&st);
            }
            stack_free(&st);
        }
        qsort(list, (size_t)n, sizeof(int), int_cmp);
        k->ing_n[k->ic] = n;
        for (int q = 0; q < n; q++) all[all_n++] = list[q];
        k->ic++;
    }
    /* getUniqueAvailIngredientItems: the distinct packed items any ingredient takes, ascending, that are at hand */
    qsort(all, (size_t)all_n, sizeof(int), int_cmp);
    for (int q = 0; q < all_n; q++) {
        if (q > 0 && all[q] == all[q - 1]) continue;
        if (rih_get(h, all[q]) > 0 && k->pc < PK_POSS) k->poss[k->pc++] = all[q];
    }
    k->data_n = k->ic + k->pc + k->ic + 2 * (k->ic * k->pc + PK_ING) + 2;
    k->data = xcalloc((size_t)k->data_n, 1);
    for (int i = 0; i < k->ic; i++)
        for (int j = 0; j < k->pc; j++)
            if (packed_contains(k->ing[i], k->ing_n[i], k->poss[j])) pk_set(k, pk_index(k, 1, j, i), 1);
}

static void pk_free(Picker *k) { free(k->data); k->data = NULL; }

static int pk_dfs(Picker *k, int n) {
    int n2 = k->pc;
    for (int i = 0; i < n2; i++) {
        if (rih_get(k->h, k->poss[i]) < n) continue;
        pk_visit(k, 0, i);
        while (k->path_n > 0) {
            int n4 = k->path_n;
            int bl = (n4 & 1) == 1;
            int n5 = k->path[n4 - 1];
            if (!bl && !pk_satisfied(k, n5)) break;
            int n6 = bl ? k->ic : n2;
            for (int n3 = 0; n3 < n6; n3++) {
                if (pk_get(k, pk_visited_index(k, bl, n3)) || !pk_connection(k, bl, n5, n3) || !pk_residual(k, bl, n5, n3)) continue;
                pk_visit(k, bl, n3);
                break;
            }
            if (k->path_n != n4) continue;
            k->path_n--;
        }
        if (k->path_n > 0) return 1;
    }
    return 0;
}

/* RecipePicker.tryPick: whether n of the recipe can be made; out (when given) the packed stack per recipe cell */
static int pk_try_pick(Picker *k, int n, int *out, int *out_n) {
    if (n <= 0) return 1;
    int picked = 0;
    while (pk_dfs(k, n)) {
        int t = k->poss[k->path[0]];   /* tryTake */
        int have = rih_get(k->h, t);
        if (have >= n) rih_put(k->h, t, have - n);
        int last = k->path_n - 1;
        pk_set(k, k->ic + k->pc + k->path[last], 1);   /* setSatisfied */
        for (int i = 0; i < last; i++) pk_toggle_residual(k, (i & 1) == 0, k->path[i], k->path[i + 1]);
        k->path_n = 0;
        memset(k->data, 0, (size_t)(k->ic + k->pc));
        picked++;
    }
    int ok = picked == k->ic;
    int fill = ok && out;
    if (fill) *out_n = 0;
    memset(k->data, 0, (size_t)(k->ic + k->pc + k->ic));
    int j6 = 0;
    for (int i = 0; i < k->slots; i++) {
        if (fill && k->empty[i]) { if (*out_n < PK_ING * 2) out[(*out_n)++] = 0; continue; }
        for (int j = 0; j < k->pc; j++) {
            if (!pk_residual(k, 0, j6, j)) continue;
            pk_toggle_residual(k, 1, j, j6);
            rih_put(k->h, k->poss[j], rih_get(k->h, k->poss[j]) + n);   /* increment */
            if (fill && *out_n < PK_ING * 2) out[(*out_n)++] = k->poss[j];
        }
        j6++;
    }
    return ok;
}

static int pk_min_ingredient_count(const Picker *k) {
    int n = 0x7FFFFFFF;
    for (int i = 0; i < k->ic; i++) {
        int n2 = 0;
        for (int q = 0; q < k->ing_n[i]; q++) { int c = rih_get(k->h, k->ing[i][q]); if (c > n2) n2 = c; }
        if (n > 0) n = n < n2 ? n : n2;
    }
    return n;
}

/* RecipeItemHelper.canCraft(recipe, out, n) */
static int rih_can_craft(Rih *h, int recipe, int n, int *out, int *out_n) {
    Picker k;
    pk_init(&k, h, recipe);
    int r = pk_try_pick(&k, n, out, out_n);
    pk_free(&k);
    return r;
}

/* RecipeItemHelper.getBiggestCraftableStack(recipe, null): RecipePicker.tryPickAll's binary search */
static int rih_biggest_craftable(Rih *h, int recipe) {
    Picker k;
    pk_init(&k, h, recipe);
    int mid = 0;
    if (k.ic > 0) {
        int lo = 0, hi = pk_min_ingredient_count(&k) + 1;
        for (;;) {
            mid = (lo + hi) / 2;
            if (pk_try_pick(&k, mid, NULL, NULL)) {
                if (hi - lo <= 1) break;
                lo = mid;
            } else {
                hi = mid;
            }
        }
    }
    pk_free(&k);
    return mid;
}

/* the inventory as GuiRecipeBook's stackedContents last saw it (InventoryPlayer.getTimesChanged stands for it) */
static uint32_t inventory_signature(const Player *p) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < INV_MAIN; i++) {
        const ItemStack *s = &p->main[i];
        uint32_t v[4] = {(uint32_t)s->id, (uint32_t)s->damage, (uint32_t)s->count, (uint32_t)(uintptr_t)s->tag};
        for (int q = 0; q < 4; q++) { h ^= v[q]; h *= 16777619u; }
    }
    return h;
}

/* IRecipe.canFit(gridWidth, gridHeight) */
static int recipe_fits(int recipe, CraftState *craft) {
    int n = crafting_recipe_ingredient_count(recipe);
    if (n <= 0) return 0;
    if (!craft) return 1;
    int gw, gh;
    if (crafting_recipe_shape(recipe, &gw, &gh)) return gw <= craft->w && gh <= craft->h;
    return n <= craft->w * craft->h;
}

/* "recipes/stick.json" -> "minecraft:stick" (the name advancements.c records) */
static void recipe_registry_name(int recipe, char *out, size_t n) {
    const char *p = crafting_recipe_name(recipe);
    if (strchr(p, ':')) { snprintf(out, n, "%s", p); return; }   /* a mod's recipe: already "<mod>:<name>" */
    if (!strncmp(p, "recipes/", 8)) p += 8;
    char buf[160];
    snprintf(buf, sizeof buf, "%s", p);
    size_t l = strlen(buf);
    if (l > 5 && !strcmp(buf + l - 5, ".json")) buf[l - 5] = 0;
    snprintf(out, n, "minecraft:%s", buf);
}

static void str_lower_copy(const char *in, char *out, size_t n) {
    size_t i = 0;
    for (; in[i] && i + 1 < n; i++) out[i] = (char)tolower((unsigned char)in[i]);
    out[i] = 0;
}

static int rl_flags(const RecipeBook *rb, int recipe) { (void)rb; return recipe < g_rflags_cap ? g_rflags[recipe] : 0; }

/* RecipeList.getRecipes(onlyCraftable): in the book and craftable (or at least fitting) */
static int rl_count_recipes(const RecipeBook *rb, const RList *l, int only_craftable) {
    int n = 0;
    for (int i = 0; i < l->n; i++) {
        int f = rl_flags(rb, l->recipes[i]);
        if ((f & RF_IN_BOOK) && (f & (only_craftable ? RF_CRAFTABLE : RF_CAN_FIT))) n++;
    }
    return n;
}

/* RecipeList.getDisplayRecipes(craftable) */
static int rl_display(const RecipeBook *rb, const RList *l, int craftable, int *out, int max) {
    int n = 0;
    for (int i = 0; i < l->n && n < max; i++) {
        int f = rl_flags(rb, l->recipes[i]);
        if ((f & RF_IN_BOOK) && (f & RF_CAN_FIT) && ((f & RF_CRAFTABLE) != 0) == craftable) out[n++] = l->recipes[i];
    }
    return n;
}

/* GuiButtonRecipe.getOrderedRecipes: craftable ones, then (unless filtering) the others */
static int rl_ordered(const RecipeBook *rb, const RList *l, int *out, int max) {
    int n = rl_display(rb, l, 1, out, max);
    if (!rb->filtering) n += rl_display(rb, l, 0, out + n, max - n);
    return n;
}

static int rl_any(const RecipeBook *rb, const RList *l, int flag) {
    for (int i = 0; i < l->n; i++) if (rl_flags(rb, l->recipes[i]) & flag) return 1;
    return 0;
}

/* ---- the lists shown by the current tab / search / filter (GuiRecipeBook.updateCollections) ---- */
static void rb_push(RecipeBook *rb, int list) {
    if (rb->count == rb->cap) {
        rb->cap = rb->cap ? rb->cap * 2 : 64;
        rb->list = xrealloc(rb->list, sizeof(int) * (size_t)rb->cap);
    }
    rb->list[rb->count++] = list;
}

/* RecipeBookPage.updateButtonsForPage -> GuiButtonRecipe.init: a button whose list (getRecipes(filtering)) holds a new
 * recipe pulses for 15 partial ticks, and recipesShown -> EntityPlayerSP.removeRecipeHighlight marks the list seen */
static void rb_init_page_buttons(RecipeBook *rb) {
    int base = rb->page * RB_PER_PAGE;
    for (int i = 0; i < RB_PER_PAGE; i++) {
        rb->anim[i] = 0.0f;
        if (base + i >= rb->count) continue;
        const RList *l = &g_lists[rb->list[base + i]];
        int want = rb->filtering ? RF_CRAFTABLE : RF_CAN_FIT, any_new = 0;
        char reg[192];
        for (int k = 0; k < l->n && !any_new; k++) {
            if (!(rl_flags(rb, l->recipes[k]) & want)) continue;
            recipe_registry_name(l->recipes[k], reg, sizeof reg);
            any_new = adv_recipe_is_new(reg);
        }
        if (!any_new) continue;
        for (int k = 0; k < l->n; k++) {
            if (!(rl_flags(rb, l->recipes[k]) & want)) continue;
            recipe_registry_name(l->recipes[k], reg, sizeof reg);
            /* EntityPlayerSP.removeRecipeHighlight: markSeen + CPacketRecipeInfo SHOWN, only for a new recipe */
            if (!adv_recipe_is_new(reg)) continue;
            adv_recipe_mark_seen(reg);
            if (net_active()) net_send_recipe_shown(11 + l->recipes[k]);   /* CraftingManager.REGISTRY id */
        }
        rb->anim[i] = 15.0f;
    }
}

/* GuiRecipeBook.sendUpdateSettings: the book's isGuiOpen / isFilteringCraftable (CPacketRecipeInfo SETTINGS) */
static void rb_send_settings(RecipeBook *rb) {
    adv_recipe_book_set_settings(rb->visible, rb->filtering);
    if (net_active()) net_send_recipe_settings(rb->visible, rb->filtering);
}

static void rb_update(RecipeBook *rb, Game *g) {
    rb->count = 0;
    rb->dirty = 0;
    if (!g->player) return;
    if (rb->refill) {   /* updateStackedContents */
        rb->refill = 0;
        rih_fill(&rb->stacked, g->player, rb->craft);
        rb->inv_sig = inventory_signature(g->player);
    }
    build_lists();
    int total = crafting_recipe_count();
    if (g_rflags_cap < total) {
        g_rflags = xrealloc(g_rflags, (size_t)total);
        memset(g_rflags + g_rflags_cap, 0, (size_t)(total - g_rflags_cap));
        g_rflags_cap = total;
    }
    char needle[64];
    str_lower_copy(rb->search.text, needle, sizeof needle);
    for (int k = 0; k < g_list_count; k++) {
        RList *l = &g_lists[k];
        if (rb->tab != TAB_SEARCH && l->tab != rb->tab) continue;
        /* RecipeList.updateKnownRecipes + canCraft: craftable asks stackedContents only for a fitting recipe */
        for (int i = 0; i < l->n; i++) {
            int r = l->recipes[i];
            char reg[192];
            recipe_registry_name(r, reg, sizeof reg);
            int in_book = adv_recipe_unlocked(reg);   /* RecipeBook.isUnlocked */
            int fit = in_book && recipe_fits(r, rb->craft);
            int craftable = fit && rih_can_craft(&rb->stacked, r, 1, NULL, NULL);
            g_rflags[r] = (unsigned char)((in_book ? RF_IN_BOOK : 0) | (fit ? RF_CAN_FIT : 0) | (craftable ? RF_CRAFTABLE : 0));
        }
        if (!rl_any(rb, l, RF_IN_BOOK) || !rl_any(rb, l, RF_CAN_FIT)) continue;
        if (needle[0]) {   /* SearchTreeManager.RECIPES: any recipe output of the list matches */
            int match = 0;
            for (int i = 0; i < l->n && !match; i++) {
                ItemStack out;
                crafting_recipe_result(l->recipes[i], &out);
                char name[160], lower[160];
                gui_item_display_name(&out, name, sizeof name);
                stack_free(&out);
                str_lower_copy(name, lower, sizeof lower);
                match = strstr(lower, needle) != NULL;
            }
            if (!match) continue;
        }
        if (rb->filtering && !rl_any(rb, l, RF_CRAFTABLE)) continue;
        rb_push(rb, k);
    }
    rb->total_pages = (rb->count + RB_PER_PAGE - 1) / RB_PER_PAGE;
    if (rb->total_pages < 1) rb->total_pages = 1;
    if (rb->page >= rb->total_pages) rb->page = 0;
    rb_init_page_buttons(rb);
}

/* GuiRecipeBook.updateTabs: the search tab and every tab with a list in the book that fits the grid
 * (GuiButtonRecipeTab.updateVisibility), one under the other; a shown tab holding a new recipe among
 * getRecipes(filtering) pulses (startAnimation) */
static void rb_update_tabs(RecipeBook *rb) {
    build_lists();
    int row = 0;
    for (int t = 0; t < RB_TAB_COUNT; t++) {
        int visible = t == TAB_SEARCH;
        for (int k = 0; k < g_list_count && !visible; k++) {
            const RList *l = &g_lists[k];
            if (l->tab != t) continue;
            int in_book = 0, fit = 0;
            for (int i = 0; i < l->n; i++) {
                char reg[192];
                recipe_registry_name(l->recipes[i], reg, sizeof reg);
                if (adv_recipe_unlocked(reg)) in_book = 1;                    /* isNotEmpty */
                if (rl_flags(rb, l->recipes[i]) & RF_CAN_FIT) fit = 1;        /* containsValidRecipes */
            }
            visible = in_book && fit;
        }
        rb->tab_visible[t] = visible;
        if (!visible) continue;
        rb->tab_y[t] = rb->y + 3 + 27 * row++;
        if (t == TAB_SEARCH) continue;
        int want = rb->filtering ? RF_CRAFTABLE : RF_CAN_FIT;
        for (int k = 0; k < g_list_count; k++) {
            const RList *l = &g_lists[k];
            if (l->tab != t) continue;
            int found = 0;
            for (int i = 0; i < l->n && !found; i++) {
                if (!(rl_flags(rb, l->recipes[i]) & want)) continue;
                char reg[192];
                recipe_registry_name(l->recipes[i], reg, sizeof reg);
                found = adv_recipe_is_new(reg);
            }
            if (found) { rb->tab_anim[t] = 15.0f; break; }
        }
    }
}

/* the deferred initVisuals (updateCollections, then updateTabs) and recipesUpdated (updateTabs, then
 * updateCollections when shown) */
static void rb_refresh(RecipeBook *rb, Game *g) {
    if (rb->recipes_updated) {
        rb->recipes_updated = 0;
        rb_update_tabs(rb);
        if (rb->visible) rb->dirty = 1;
    }
    if (!rb->visible) return;
    if (rb->init_pending) {
        rb->init_pending = 0;
        rb_update(rb, g);
        rb_update_tabs(rb);
    }
    if (rb->dirty) rb_update(rb, g);
}

/* ---------------------------------------------------------------- lifecycle */
/* the book of the open crafting screen (at most one exists): SPacketPlaceGhostRecipe goes to it */
static RecipeBook *g_live_book;

RecipeBook *recipe_book_create(CraftState *craft) {
    RecipeBook *rb = xcalloc(1, sizeof *rb);
    g_live_book = rb;
    rb->craft = craft;
    rb->ghost = -1;
    rb->hovered = -1;
    rb->dirty = 1;
    rb->tab_triggered[TAB_SEARCH] = 1;
    rb->visible = adv_recipe_book_gui_open();       /* GuiRecipeBook.isVisible = RecipeBook.isGuiOpen */
    rb->filtering = adv_recipe_book_filtering();
    crafting_init();
    return rb;
}

void recipe_book_free(RecipeBook *rb) {
    if (!rb) return;
    if (g_live_book == rb) g_live_book = NULL;
    free(rb->list);
    free(rb);
}

/* IRecipeShownListener.recipesUpdated: the player's recipe book changed (advancements.c) */
void recipe_book_recipes_updated(void) {
    if (g_live_book) g_live_book->recipes_updated = 1;
}

int recipe_book_visible(const RecipeBook *rb) { return rb && rb->visible; }

/* The open screen's book as GuiRecipeBook's fields hold it - isVisible, xOffset, width, height - and its tab count:
 * what a mod reads of IRecipeShownListener.getRecipeGui() (JEI keeps its item list clear of the panel and its
 * tabs). 0 when no screen has a book. */
int recipe_book_state(int out[5]) {
    const RecipeBook *rb = g_live_book;
    if (!rb) return 0;
    out[0] = rb->visible;
    out[1] = rb->narrow ? 0 : 86;
    out[2] = rb->screen_w;
    out[3] = rb->screen_h;
    out[4] = RB_TAB_COUNT;
    return 1;
}
int recipe_book_narrow(const RecipeBook *rb) { return rb && rb->narrow; }

int recipe_book_layout(RecipeBook *rb, ContainerScreen *cs, Game *g, int screen_w, int screen_h) {
    rb->narrow = screen_w < 379;
    rb->screen_w = screen_w;
    rb->screen_h = screen_h;
    int x_offset = rb->narrow ? 0 : 86;
    rb->x = (screen_w - RB_W) / 2 - x_offset;
    rb->y = (screen_h - RB_H) / 2;
    textfield_init(&rb->search, rb->x + 25, rb->y + 14, 80, FONT_HEIGHT + 5, 50);
    rb->search.bordered = 0;
    rb->dirty = 1;
    rb->init_pending = 1;
    rb->refill = 1;
    rb->ov_visible = 0;
    /* func_194303_a: the search tab becomes the current one again (the tab that was current stays drawn selected,
     * as vanilla does not reset its stateTriggered) */
    rb->tab = TAB_SEARCH;
    rb->tab_triggered[TAB_SEARCH] = 1;
    rb->page = 0;
    (void)cs; (void)g;
    /* GuiRecipeBook.updateScreenPosition */
    return rb->visible && !rb->narrow ? 177 + (screen_w - cs->xsize - 200) / 2 : (screen_w - cs->xsize) / 2;
}

/* GuiInventory / GuiCrafting's recipe button: initVisuals, toggleVisibility, the window moves; the current tab stays */
void recipe_book_toggle(RecipeBook *rb, ContainerScreen *cs, Game *g) {
    rb->visible = !rb->visible;
    if (!rb->visible) { rb->ghost = -1; rb->ov_visible = 0; }
    rb_send_settings(rb);
    int tab = rb->tab, page = rb->page, triggered[RB_TAB_COUNT];
    memcpy(triggered, rb->tab_triggered, sizeof triggered);
    cs->left = recipe_book_layout(rb, cs, g, g->scaled_width, g->scaled_height);
    rb->tab = tab;
    rb->page = page;
    memcpy(rb->tab_triggered, triggered, sizeof triggered);
    cs->top = (g->scaled_height - cs->ysize) / 2;
}

void recipe_book_slot_clicked(RecipeBook *rb, int slot) {
    if (rb && slot <= 9) { rb->ghost = -1; rb->refill = 1; rb->dirty = 1; }
}

void recipe_book_tick(RecipeBook *rb, ContainerScreen *cs, Game *g) {
    (void)cs;
    rb_refresh(rb, g);
    if (!rb->visible) return;
    /* GuiRecipeBook.tick: the inventory changed - stackedContents again, then updateCollections */
    if (g->player && inventory_signature(g->player) != rb->inv_sig) { rb->refill = 1; rb_update(rb, g); }
    textfield_tick(&rb->search);
}

/* ---------------------------------------------------------------- drawing */
static void rb_button_pos(RecipeBook *rb, int i, int *x, int *y) {
    *x = rb->x + 11 + 25 * (i % 5);
    *y = rb->y + 31 + 25 * (i / 5);
}

static void rb_tab_pos(RecipeBook *rb, int t, int *x, int *y) {
    *x = rb->x - 30;
    *y = rb->tab_y[t];
}

static void rb_toggle_pos(RecipeBook *rb, int *x, int *y) { *x = rb->x + 110; *y = rb->y + 12; }
static void rb_back_pos(RecipeBook *rb, int *x, int *y) { *x = rb->x + 38; *y = rb->y + 137; }
static void rb_fwd_pos(RecipeBook *rb, int *x, int *y) { *x = rb->x + 93; *y = rb->y + 137; }

static int hit(int x, int y, int w, int h, int mx, int my) { return mx >= x && my >= y && mx < x + w && my < y + h; }

/* GuiButtonRecipe: the recipe the button currently shows (currentIndex = floor(time / 30) % size) */
static int button_recipe(RecipeBook *rb, const RList *l, int *ordered_n) {
    int ord[256];
    int n = rl_ordered(rb, l, ord, 256);
    if (ordered_n) *ordered_n = n;
    if (n <= 0) return l->n ? l->recipes[0] : -1;
    return ord[(int)floorf(rb->time / 30.0f) % n];
}

void recipe_book_draw(RecipeBook *rb, ContainerScreen *cs, Game *g, int mx, int my) {
    (void)cs;
    rb_refresh(rb, g);
    if (!rb->visible) return;
    glColor4f(1, 1, 1, 1);
    tex_bind(RB_TEX);
    gui_draw_tex(rb->x, rb->y, 1, 1, RB_W, RB_H);
    /* tabs (GuiButtonRecipeTab.drawButton: 35x27 at u 153, or 188 two to the left when selected, v 2; a pulsing
     * tab is stretched vertically by 1 + 0.1 sin(animationTime / 15 pi) about (x + 8, y + 12)) */
    for (int t = 0; t < RB_TAB_COUNT; t++) {
        if (!rb->tab_visible[t]) continue;
        int tx, ty;
        rb_tab_pos(rb, t, &tx, &ty);
        int selected = rb->tab_triggered[t];
        int pulse = rb->tab_anim[t] > 0.0f;
        if (pulse) {
            float f = 1.0f + 0.1f * (float)sin(rb->tab_anim[t] / 15.0f * (float)M_PI);
            glPushMatrix();
            glTranslatef((float)(tx + 8), (float)(ty + 12), 0.0f);
            glScalef(1.0f, f, 1.0f);
            glTranslatef((float)-(tx + 8), (float)-(ty + 12), 0.0f);
        }
        tex_bind(RB_TEX);
        glColor4f(1, 1, 1, 1);
        gui_draw_tex(selected ? tx - 2 : tx, ty, 153 + (selected ? 35 : 0), 2, 35, 27);
        if (TAB_ICON2[t]) {
            ItemStack a = stack_make(TAB_ICON1[t], 1, 0), b = stack_make(TAB_ICON2[t], 1, 0);
            gui_draw_item(&a, tx + 3, ty + 5);
            gui_draw_item(&b, tx + 14, ty + 5);
            stack_free(&a);
            stack_free(&b);
        } else {
            ItemStack a = stack_make(TAB_ICON1[t], 1, 0);
            gui_draw_item(&a, tx + 9, ty + 5);
            stack_free(&a);
        }
        if (pulse) {
            glPopMatrix();
            rb->tab_anim[t] -= g->tick_length;
        }
    }
    /* "show craftable only" toggle (GuiButtonToggle 26x16 at u 152/180, v 41/59) */
    int bx, by;
    rb_toggle_pos(rb, &bx, &by);
    tex_bind(RB_TEX);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(bx, by, 152 + (rb->filtering ? 28 : 0), 41 + (hit(bx, by, 26, 16, mx, my) ? 18 : 0), 26, 16);
    textfield_draw(&rb->search);
    /* page arrows + counter (RecipeBookPage.render) */
    if (rb->total_pages > 1) {
        char num[32];
        snprintf(num, sizeof num, "%d/%d", rb->page + 1, rb->total_pages);
        font_draw(num, (float)(rb->x - font_width(num) / 2 + 73), (float)(rb->y + 141), 0xFFFFFF);
    }
    /* recipe buttons (GuiButtonRecipe.drawButton); time stands still while ctrl is held */
    if (!plat_key_down(KEY_LCONTROL) && !plat_key_down(KEY_RCONTROL)) rb->time += g->tick_length;   /* drawButton's partialTicks */
    rb->hovered = -1;
    int base = rb->page * RB_PER_PAGE;
    for (int i = 0; i < RB_PER_PAGE; i++) {
        int idx = base + i;
        if (idx >= rb->count) break;
        const RList *l = &g_lists[rb->list[idx]];
        int x, y;
        rb_button_pos(rb, i, &x, &y);
        if (hit(x, y, 25, 25, mx, my)) rb->hovered = idx;
        tex_bind(RB_TEX);
        glColor4f(1, 1, 1, 1);
        int u = rl_any(rb, l, RF_CRAFTABLE) ? 29 : 54;
        int v = 206 + (rl_count_recipes(rb, l, rb->filtering) > 1 ? 25 : 0);
        int pulse = rb->anim[i] > 0.0f;
        if (pulse) {   /* a new recipe: scale 1 + 0.1 sin(animationTime / 15 pi) about (x + 8, y + 12) */
            float f2 = 1.0f + 0.1f * (float)sin(rb->anim[i] / 15.0f * (float)M_PI);
            glPushMatrix();
            glTranslatef((float)(x + 8), (float)(y + 12), 0.0f);
            glScalef(f2, f2, 1.0f);
            glTranslatef((float)-(x + 8), (float)-(y + 12), 0.0f);
            rb->anim[i] -= g->tick_length;
        }
        gui_draw_tex(x, y, u, v, 25, 25);
        int n;
        int r = button_recipe(rb, l, &n);
        ItemStack out;
        crafting_recipe_result(r, &out);
        int off = 4;
        if (l->single_result && n > 1) { gui_draw_item(&out, x + off + 1, y + off + 1); off--; }   /* stacked look */
        gui_draw_item(&out, x + off, y + off);   /* renderItemAndEffectIntoGUI: no stack size overlay */
        stack_free(&out);
        if (pulse) glPopMatrix();
    }
    if (rb->total_pages > 1) {
        int fx, fy;
        if (rb->page > 0) {
            rb_back_pos(rb, &fx, &fy);
            tex_bind(RB_TEX);
            glColor4f(1, 1, 1, 1);
            gui_draw_tex(fx, fy, 1 + 13, 208 + (hit(fx, fy, 12, 17, mx, my) ? 18 : 0), 12, 17);
        }
        if (rb->page < rb->total_pages - 1) {
            rb_fwd_pos(rb, &fx, &fy);
            tex_bind(RB_TEX);
            glColor4f(1, 1, 1, 1);
            gui_draw_tex(fx, fy, 1, 208 + (hit(fx, fy, 12, 17, mx, my) ? 18 : 0), 12, 17);
        }
    }
    glColor4f(1, 1, 1, 1);
}

/* GhostRecipe.render: the recipe laid over the (empty) crafting grid */
void recipe_book_draw_ghost(RecipeBook *rb, ContainerScreen *cs, Game *g) {
    (void)g;
    if (!rb->visible || rb->ghost < 0 || !rb->craft) return;
    int gw, gh;
    int shaped = crafting_recipe_shape(rb->ghost, &gw, &gh);
    int n = crafting_recipe_ingredient_count(rb->ghost);
    for (int i = 0; i < n; i++) {
        int slot;
        if (shaped) {
            int col = i % gw, row = i / gw;
            if (col >= rb->craft->w || row >= rb->craft->h) continue;
            slot = row * rb->craft->w + col;
        } else {
            slot = i;
        }
        if (slot >= rb->craft->w * rb->craft->h) continue;
        ItemStack st;
        if (!crafting_recipe_ingredient(rb->ghost, i, 0, &st)) { stack_free(&st); continue; }
        int ci = rb->craft->first_grid_slot + slot;
        if (ci < 0 || ci >= cs->c.count) { stack_free(&st); continue; }
        int x = cs->left + cs->c.slots[ci].x, y = cs->top + cs->c.slots[ci].y;
        gui_draw_rect(x, y, x + 16, y + 16, 0x30FFFFFFu);
        gui_draw_item(&st, x, y);
        stack_free(&st);
    }
    /* the result is shown in the output slot */
    ItemStack out;
    crafting_recipe_result(rb->ghost, &out);
    if (!stack_empty(&out) && cs->c.count > 0) {
        int x = cs->left + cs->c.slots[0].x, y = cs->top + cs->c.slots[0].y;
        gui_draw_rect(x, y, x + 16, y + 16, 0x30FFFFFFu);
        gui_draw_item(&out, x, y);
    }
    stack_free(&out);
}

/* ---------------------------------------------------------------- GuiRecipeOverlay */
static int ov_columns(int n) { return n <= 16 ? 4 : 5; }

static void ov_button_pos(const RecipeBook *rb, int i, int *x, int *y) {
    int cols = ov_columns(rb->ov_n);
    *x = rb->ov_x + 4 + 25 * (i % cols);
    *y = rb->ov_y + 5 + 25 * (i / cols);
}

/* GuiRecipeOverlay.init(list, buttonX, buttonY, centreX, centreY, buttonWidth 25) */
static void ov_open(RecipeBook *rb, int list, int bx, int by) {
    const RList *l = &g_lists[list];
    int n = rl_display(rb, l, 1, rb->ov_recipes, OV_MAX);
    rb->ov_craftable_n = n;
    if (!rb->filtering) n += rl_display(rb, l, 0, rb->ov_recipes + n, OV_MAX - n);
    rb->ov_n = n;
    rb->ov_list = list;
    int cols = ov_columns(n), rows = (int)ceilf((float)n / (float)cols);
    int cx = rb->x + RB_W / 2, cy = rb->y + 13 + RB_H / 2;
    const float f = 25.0f;
    rb->ov_x = bx;
    rb->ov_y = by;
    float f7 = (float)(rb->ov_x + (n < cols ? n : cols) * 25), f6 = (float)(cx + 50);
    if (f7 > f6) rb->ov_x = (int)((float)rb->ov_x - f * (float)(int)((f7 - f6) / f));
    float f5 = (float)(rb->ov_y + rows * 25), f4 = (float)(cy + 50);
    if (f5 > f4) rb->ov_y = (int)((float)rb->ov_y - f * ceilf((f5 - f4) / f));
    float f3 = (float)rb->ov_y, f2 = (float)(cy - 100);
    if (f3 < f2) rb->ov_y = (int)((float)rb->ov_y - f * ceilf((f3 - f2) / f));
    rb->ov_visible = 1;
}

/* nineInchSprite: a frame from the 24 px cell at (82, 208) with 4 px borders around cols x rows cells */
static void ov_frame(const RecipeBook *rb, int cols, int rows) {
    const int c = 24, b = 4, u = 82, v = 208;
    int x = rb->ov_x, y = rb->ov_y;
    gui_draw_tex(x, y, u, v, b, b);
    gui_draw_tex(x + b * 2 + cols * c, y, u + c + b, v, b, b);
    gui_draw_tex(x, y + b * 2 + rows * c, u, v + c + b, b, b);
    gui_draw_tex(x + b * 2 + cols * c, y + b * 2 + rows * c, u + c + b, v + c + b, b, b);
    for (int i = 0; i < cols; i++) {
        gui_draw_tex(x + b + i * c, y, u + b, v, c, b);
        gui_draw_tex(x + b + (i + 1) * c, y, u + b, v, b, b);
        for (int j = 0; j < rows; j++) {
            if (i == 0) {
                gui_draw_tex(x, y + b + j * c, u, v + b, b, c);
                gui_draw_tex(x, y + b + (j + 1) * c, u, v + b, b, b);
            }
            gui_draw_tex(x + b + i * c, y + b + j * c, u + b, v + b, c, c);
            gui_draw_tex(x + b + (i + 1) * c, y + b + j * c, u + b, v + b, b, c);
            gui_draw_tex(x + b + i * c, y + b + (j + 1) * c, u + b, v + b, c, b);
            gui_draw_tex(x + b + (i + 1) * c - 1, y + b + (j + 1) * c - 1, u + b, v + b, b + 1, b + 1);
            if (i != cols - 1) continue;
            gui_draw_tex(x + b * 2 + cols * c, y + b + j * c, u + c + b, v + b, b, c);
            gui_draw_tex(x + b * 2 + cols * c, y + b + (j + 1) * c, u + c + b, v + b, b, b);
        }
        gui_draw_tex(x + b + i * c, y + b * 2 + rows * c, u + b, v + c + b, c, b);
        gui_draw_tex(x + b + (i + 1) * c, y + b * 2 + rows * c, u + b, v + c + b, b, b);
    }
}

/* GuiRecipeOverlay.render */
static void ov_draw(RecipeBook *rb, Game *g, int mx, int my) {
    if (!rb->ov_visible) return;
    rb->ov_time += g->partial;
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 1, 1, 1);
    tex_bind(RB_TEX);
    int cols = ov_columns(rb->ov_n);
    ov_frame(rb, rb->ov_n < cols ? rb->ov_n : cols, (int)ceilf((float)rb->ov_n / (float)cols));
    glDisable(GL_BLEND);
    for (int k = 0; k < rb->ov_n; k++) {
        int r = rb->ov_recipes[k], x, y;
        ov_button_pos(rb, k, &x, &y);
        int craftable = k < rb->ov_craftable_n;
        int hov = mx >= x && my >= y && mx < x + 24 && my < y + 24;
        tex_bind(RB_TEX);
        glColor4f(1, 1, 1, 1);
        gui_draw_tex(x, y, 152 + (craftable ? 0 : 26), 78 + (hov ? 26 : 0), 24, 24);
        int w = 3, h = 3;
        int shaped = crafting_recipe_shape(r, &w, &h);
        if (!shaped) { w = 3; h = 3; }
        int count = crafting_recipe_ingredient_count(r), next = 0;
        for (int i = 0; i < h; i++) {
            for (int j = 0; j < w; j++) {
                if (next >= count) continue;
                int slot = next++;
                ItemStack opt;
                int options = crafting_recipe_ingredient(r, slot, 0, &opt);
                stack_free(&opt);
                if (options <= 0) continue;
                crafting_recipe_ingredient(r, slot, (int)floorf(rb->ov_time / 30.0f) % options, &opt);
                glPushMatrix();
                glScalef(0.42f, 0.42f, 1.0f);
                gui_draw_item(&opt, (int)((float)(x + 3 + j * 7) / 0.42f - 3.0f), (int)((float)(y + 3 + i * 7) / 0.42f - 3.0f));
                glPopMatrix();
                stack_free(&opt);
            }
        }
    }
    glColor4f(1, 1, 1, 1);
}

/* the overlay sits above the container (translate z 170), then the button tooltip when no overlay is open */
void recipe_book_draw_tooltip(RecipeBook *rb, ContainerScreen *cs, Game *g, int mx, int my) {
    (void)cs;
    if (!rb->visible) return;
    if (rb->ov_visible) { ov_draw(rb, g, mx, my); return; }
    if (rb->hovered < 0 || rb->hovered >= rb->count) return;
    /* GuiButtonRecipe.getToolTipText: the item tooltip + "More recipes" when the list has several */
    const RList *l = &g_lists[rb->list[rb->hovered]];
    ItemStack out;
    crafting_recipe_result(button_recipe(rb, l, NULL), &out);
    if (!stack_empty(&out)) {
        static char lines[32][256];
        int n = gui_item_tooltip_lines(&out, lines, 31);
        if (rl_count_recipes(rb, l, rb->filtering) > 1) snprintf(lines[n++], 256, "%s", i18n("gui.recipebook.moreRecipes"));
        const char *ptr[32];
        for (int i = 0; i < n; i++) ptr[i] = lines[i];
        gui_draw_tooltip(g, ptr, n, mx, my);
    }
    stack_free(&out);
}

/* the GuiButtonImage that opens the book, drawn by the container screen
 * (GuiInventory uses u/v 178,0 of inventory.png; GuiCrafting 0,168 of crafting_table.png) */
void recipe_book_draw_button(RecipeBook *rb, int x, int y, const char *texture, int u, int v, int mx, int my) {
    (void)rb;
    tex_bind(texture);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(x, y, u, v + (hit(x, y, 20, 18, mx, my) ? 19 : 0), 20, 18);
}

int recipe_book_button_hit(int x, int y, int mx, int my) { return hit(x, y, 20, 18, mx, my); }

/* [forgegui2] gui_container.h: "this.recipeButton = new GuiButtonImage(10, x, y, 20, 18, ...);
 * this.buttonList.add(this.recipeButton)" */
void cs_book_button_init(ContainerScreen *cs, int x, int y) {
    button_init(&cs->book_button, 10, x, y, 20, 18, "");
    screen_button_ref(&cs->book_button);
}

void cs_book_button_draw(ContainerScreen *cs, const char *texture, int u, int v, int mx, int my) {
    const Button *b = &cs->book_button;
    if (!b->visible || b->removed) return;
    tex_bind(texture);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(b->x, b->y, u, v + (hit(b->x, b->y, b->w, b->h, mx, my) ? 19 : 0), b->w, b->h);
}

/* GuiScreen.mouseClicked over the button: ActionPerformedEvent.Pre (game.c), the sound, actionPerformed, Post;
 * [forgegui3] past it, the mods' buttons (game.c screen_buttons_click: [forgegui4] each the press is on) */
int cs_book_button_press(ContainerScreen *cs, int mx, int my, int button, ScreenAction act) {
    Button *own[1] = {&cs->book_button};
    if (button != 0) return 0;
    int on = button_hit(&cs->book_button, mx, my);
    return screen_buttons_click(own, 1, mx, my, act) == 2 ? 2 : on;
}

/* ---------------------------------------------------------------- placing a recipe
 * ContainerPlayer/ContainerWorkbench + RecipeItemHelper on the server; done locally here. */
/* InventoryPlayer.storeItemStack: the selected slot, the off hand (40), then the main inventory - a stack that
 * canMergeStacks below both limits; else getFirstEmptyStack; -1 for none */
static int inv_slot_for_return(Player *p, const ItemStack *st) {
    #define CAN_MERGE(s) (!stack_empty(s) && stack_can_merge((s), st) && (s)->count < stack_max_size(s) && (s)->count < 64)
    if (CAN_MERGE(&p->main[p->current_item])) return p->current_item;
    if (CAN_MERGE(&p->offhand)) return 40;
    for (int i = 0; i < INV_MAIN; i++) if (CAN_MERGE(&p->main[i])) return i;
    #undef CAN_MERGE
    for (int i = 0; i < INV_MAIN; i++) if (stack_empty(&p->main[i])) return i;
    return -1;
}

/* InventoryPlayer.add(slot, one item): addResource into that slot; with no slot, storePartialItemStack finds none
 * either (the grid was checked first), and the item is gone, as it is in vanilla in creative mode */
static void inv_add_one(Player *p, int slot, const ItemStack *one) {
    if (slot < 0) return;
    ItemStack *dst = slot == 40 ? &p->offhand : &p->main[slot];
    if (stack_damaged(one)) {   /* a damaged item takes the slot whole */
        stack_free(dst);
        *dst = stack_copy(one);
        dst->animations_to_go = 5;
        return;
    }
    if (stack_empty(dst)) { stack_free(dst); *dst = stack_copy(one); dst->count = 0; }
    if (dst->count < stack_max_size(dst) && dst->count < 64) { dst->count++; dst->animations_to_go = 5; }
}

/* func_194326_a: the grid back into the inventory an item at a time, then the grid and result cleared */
static void grid_return(Player *p, CraftState *cst) {
    for (int i = 0; i < cst->w * cst->h; i++) {
        ItemStack *g = &cst->grid[i];
        while (!stack_empty(g)) {
            ItemStack one = stack_copy(g);
            one.count = 1;
            inv_add_one(p, inv_slot_for_return(p, g), &one);
            stack_free(&one);
            g->count--;   /* decrStackSize(i, 1) */
        }
        stack_free(g);
        memset(g, 0, sizeof *g);
    }
    stack_free(&cst->result);
    memset(&cst->result, 0, sizeof cst->result);
}

/* func_194328_c: every stack in the grid has somewhere to go */
static int grid_can_return(Player *p, CraftState *cst) {
    for (int i = 0; i < cst->w * cst->h; i++)
        if (!stack_empty(&cst->grid[i]) && inv_slot_for_return(p, &cst->grid[i]) < 0) return 0;
    return 1;
}

/* InventoryPlayer.findSlotMatchingUnusedItem: stackEqualExact (same item, metadata when it has subtypes, same tag)
 * and neither damaged, enchanted nor named */
static int inv_find_unused(Player *p, const ItemStack *want) {
    const Item *it = item_by_id(want->id);
    int sub = it && it->cls->has_subtypes(it);
    for (int i = 0; i < INV_MAIN; i++) {
        const ItemStack *s = &p->main[i];
        if (stack_empty(s) || s->id != want->id || (sub && s->damage != want->damage) || !stack_tags_equal(want, s)) continue;
        if (stack_damaged(s) || stack_enchanted(s) || stack_named(s)) continue;
        return i;
    }
    return -1;
}

/* func_194325_a: one of the stack from the inventory into the grid cell (added to whatever is there) */
static void grid_take_one(Player *p, ItemStack *cell, const ItemStack *want) {
    int n = inv_find_unused(p, want);
    if (n < 0) return;
    ItemStack one = stack_copy(&p->main[n]);
    if (stack_empty(&one)) { stack_free(&one); return; }
    if (p->main[n].count > 1) p->main[n].count--;
    else { stack_free(&p->main[n]); memset(&p->main[n], 0, sizeof p->main[n]); }
    one.count = 1;
    if (stack_empty(cell)) { stack_free(cell); *cell = one; }
    else { cell->count++; stack_free(&one); }
}

/* ServerRecipeBookHelper.func_194327_a - a recipe clicked in the book (CPacketPlaceRecipe), for player p and the
 * crafting grid of its open window: nothing unless the recipe is unlocked and (outside creative) the grid can be
 * emptied; with the ingredients at hand the grid is laid out (func_194329_b), otherwise emptied, and the answer is a
 * ghost recipe. Returns 1 when laid out (or left as it was), 0 when the ghost recipe is due, -1 for nothing. */
int recipe_place_into_grid(Player *p, CraftState *cst, int recipe, int all) {
    if (!p || !cst || recipe < 0 || recipe >= crafting_recipe_count()) return -1;
    char reg[192];
    recipe_registry_name(recipe, reg, sizeof reg);
    if (!adv_player_recipe_unlocked(p, reg)) return -1;
    if (!grid_can_return(p, cst) && !p->is_creative) return -1;
    Rih h;
    rih_fill(&h, p, cst);
    if (!rih_can_craft(&h, recipe, 1, NULL, NULL)) {
        grid_return(p, cst);
        craft_recompute(cst);
        return 0;
    }
    /* func_194329_b */
    int matches = crafting_find(cst->grid, cst->w, cst->h, NULL) == recipe;   /* recipe.matches(grid) */
    int biggest = rih_biggest_craftable(&h, recipe);
    if (matches) {
        int full = 1;
        for (int i = 0; i < cst->w * cst->h; i++) {
            const ItemStack *s = &cst->grid[i];
            if (stack_empty(s)) continue;
            int cap = biggest < stack_max_size(s) ? biggest : stack_max_size(s);
            if (cap > s->count) full = 0;
        }
        if (full) return 1;
    }
    int n = 1;   /* func_194324_a */
    if (all) {
        n = biggest;
    } else if (matches) {
        n = 64;
        for (int i = 0; i < cst->w * cst->h; i++)
            if (!stack_empty(&cst->grid[i]) && n > cst->grid[i].count) n = cst->grid[i].count;
        if (n < 64) n++;
    }
    int list[PK_ING * 2], list_n = 0;
    if (!rih_can_craft(&h, recipe, n, list, &list_n)) return 1;
    int n3 = n;
    for (int i = 0; i < list_n; i++) {
        int mx = 64;   /* unpack(0) is ItemStack.EMPTY: air stacks to 64 */
        if (list[i]) {
            ItemStack u = stack_make(list[i] >> 16 & 0xFFFF, 1, list[i] & 0xFFFF);
            mx = stack_max_size(&u);
            stack_free(&u);
        }
        if (mx < n3) n3 = mx;
    }
    n = n3;
    if (!rih_can_craft(&h, recipe, n, list, &list_n)) return 1;
    grid_return(p, cst);
    /* func_194323_a: the cells row by row, a shaped recipe in its own width and height */
    int rw = cst->w, rh = cst->h, gw, gh;
    if (crafting_recipe_shape(recipe, &gw, &gh)) { rw = gw; rh = gh; }
    int cell = 0, li = 0;
    for (int i = 0; i < cst->w && rh != i; i++) {
        for (int j = 0; j < cst->h; j++) {
            if (rw == j || li >= list_n) { cell += cst->w - j; break; }
            int packed = list[li++];
            if (!packed) { cell++; continue; }
            ItemStack want = stack_make(packed >> 16 & 0xFFFF, 1, packed & 0xFFFF);
            for (int k = 0; k < n && cell < 9; k++) grid_take_one(p, &cst->grid[cell], &want);
            stack_free(&want);
            cell++;
        }
        if (li >= list_n) break;
    }
    craft_recompute(cst);
    return 1;
}

static void place_recipe(RecipeBook *rb, ContainerScreen *cs, Game *g, int recipe, int all) {
    if (recipe_place_into_grid(g->player, rb->craft, recipe, all) == 0) rb->ghost = recipe;
    cs->c.dirty = 1;
    rb->refill = 1;
    rb->dirty = 1;
}

/* GuiRecipeBook.mouseClicked after RecipeBookPage reported a recipe: ghost it, or place it when craftable */
static void recipe_clicked(RecipeBook *rb, ContainerScreen *cs, Game *g, int recipe, int button) {
    int craftable = (rl_flags(rb, recipe) & RF_CRAFTABLE) != 0;
    if (!craftable && rb->ghost == recipe) return;   /* clicking the ghost recipe again does nothing */
    rb->ghost = -1;
    int shift = plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT);
    if (net_active()) {
        /* PlayerControllerMP.func_194338_a: CPacketPlaceRecipe for the open container; the server fills the grid or
         * answers with SPacketPlaceGhostRecipe */
        net_send_place_recipe(g_net.window_id, 11 + recipe, shift);
    } else {
        place_recipe(rb, cs, g, recipe, shift);   /* the same, done here */
    }
    if (rb->narrow && button == 0) recipe_book_toggle(rb, cs, g);   /* !isOffsetNextToMainGUI: the book closes */
}

/* ---------------------------------------------------------------- input */
int recipe_book_mouse_down(RecipeBook *rb, ContainerScreen *cs, Game *g, int mx, int my, int button) {
    if (!rb->visible) return 0;
    int x, y;
    /* RecipeBookPage.mouseClicked: an open overlay takes every click */
    if (rb->ov_visible) {
        int chosen = -1;
        if (button == 0)
            for (int k = 0; k < rb->ov_n && chosen < 0; k++) {
                ov_button_pos(rb, k, &x, &y);
                if (hit(x, y, 24, 24, mx, my)) chosen = rb->ov_recipes[k];
            }
        if (chosen >= 0) { gui_play_click(); recipe_clicked(rb, cs, g, chosen, button); }
        else rb->ov_visible = 0;
        return 1;
    }
    if (rb->total_pages > 1 && button == 0) {
        rb_fwd_pos(rb, &x, &y);
        if (rb->page < rb->total_pages - 1 && hit(x, y, 12, 17, mx, my)) { rb->page++; rb_init_page_buttons(rb); gui_play_click(); return 1; }
        rb_back_pos(rb, &x, &y);
        if (rb->page > 0 && hit(x, y, 12, 17, mx, my)) { rb->page--; rb_init_page_buttons(rb); gui_play_click(); return 1; }
    }
    /* recipe buttons: left click uses the shown recipe, any other button opens the alternatives */
    int base = rb->page * RB_PER_PAGE;
    for (int i = 0; i < RB_PER_PAGE && base + i < rb->count; i++) {
        rb_button_pos(rb, i, &x, &y);
        if (!hit(x, y, 25, 25, mx, my)) continue;
        gui_play_click();
        const RList *l = &g_lists[rb->list[base + i]];
        int n;
        int recipe = button_recipe(rb, l, &n);
        if (button == 0) recipe_clicked(rb, cs, g, recipe, button);
        else if (n > 1) ov_open(rb, rb->list[base + i], x, y);   /* !isOnlyOption */
        return 1;
    }
    if (button != 0) return 0;
    /* the search bar */
    if (hit(rb->search.x - 1, rb->search.y - 1, rb->search.w + 2, rb->search.h + 2, mx, my)) {
        textfield_click(&rb->search, mx, my, button);
        rb->search.focused = 1;
        return 1;
    }
    rb->search.focused = 0;
    rb_toggle_pos(rb, &x, &y);
    if (hit(x, y, 26, 16, mx, my)) {
        rb->filtering = !rb->filtering;
        rb->page = 0;
        rb->dirty = 1;
        rb_send_settings(rb);
        gui_play_click();
        return 1;
    }
    /* tabs (GuiButton.mousePressed: a shown tab's own 35 x 27, wherever its selected picture is drawn) */
    for (int t = 0; t < RB_TAB_COUNT; t++) {
        if (!rb->tab_visible[t]) continue;
        rb_tab_pos(rb, t, &x, &y);
        if (hit(x, y, 35, 27, mx, my)) {
            if (rb->tab != t) {
                gui_play_click();
                rb->tab_triggered[rb->tab] = 0;
                rb->tab = t;
                rb->tab_triggered[t] = 1;
                rb->page = 0;   /* updateCollections(true) */
                rb->dirty = 1;
            }
            return 1;
        }
    }
    /* clicks inside the panel are swallowed so they do not reach the container slots ([forgegui4] the buttonList's
     * buttons get them: vanilla's false) */
    return hit(rb->x, rb->y, RB_W, RB_H, mx, my) ? 2 : 0;
}

int recipe_book_key(RecipeBook *rb, ContainerScreen *cs, Game *g, int key, uint32_t chr) {
    (void)cs; (void)g;
    if (!rb->visible) return 0;
    /* only a book that covers the container (!isOffsetNextToMainGUI) closes on ESC; otherwise ESC closes the screen */
    if (key == KEY_ESCAPE && rb->narrow) { rb->visible = 0; rb->ghost = -1; rb->ov_visible = 0; rb_send_settings(rb); return 1; }
    if (!rb->search.focused) return 0;
    char before[256];
    snprintf(before, sizeof before, "%s", rb->search.text);
    if (!textfield_key(&rb->search, key, chr)) return 0;
    if (strcmp(before, rb->search.text)) { rb->page = 0; rb->dirty = 1; }
    return 1;
}

/* ---------------------------------------------------------------- test access */
int recipe_book_list_count(void) { build_lists(); return g_list_count; }
int recipe_book_list_size(int list) { build_lists(); return list >= 0 && list < g_list_count ? g_lists[list].n : 0; }
int recipe_book_list_of(int recipe) {
    build_lists();
    for (int k = 0; k < g_list_count; k++)
        for (int i = 0; i < g_lists[k].n; i++) if (g_lists[k].recipes[i] == recipe) return k;
    return -1;
}

/* NetHandlerPlayClient.handlePlaceGhostRecipe -> GuiRecipeBook.setupGhostRecipe (recipe = crafting recipe index) */
void recipe_book_server_ghost(int recipe) {
    if (!g_live_book || recipe < 0 || recipe >= crafting_recipe_count()) return;
    g_live_book->ghost = recipe;
}

int recipe_book_ghost(void) { return g_live_book ? g_live_book->ghost : -1; }
