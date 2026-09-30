/* gui_recipebook.c - GuiRecipeBook (+ RecipeBookPage, RecipeList, GuiButtonRecipe, GuiButtonRecipeTab, GhostRecipe,
 * GuiRecipeOverlay) of Minecraft 1.12.2: the recipe panel that slides out of the survival inventory and the crafting
 * table screen.
 *
 * Recipes are grouped like RecipeBookClient: per tab, recipes that share a "group" in their JSON form one RecipeList
 * (one button that cycles through its recipes every 30 partial ticks), every other recipe is a list of its own.
 * Right-clicking a button with more than one option opens GuiRecipeOverlay, the popup with one small button per
 * recipe (craftable ones first) showing the ingredients at 0.42 scale.
 *
 * Deviations from vanilla, all noted in the report:
 *   - the tab a recipe belongs to is derived from its result item (Item.getCreativeTab is not modelled);
 *   - "unlocked" comes from advancements.c (adv_recipe_unlocked) or the ingredients being at hand. The book state
 *     (open, craftable filter, new recipes) is the player's RecipeBookServer in advancements.c, saved in the player
 *     NBT; a new recipe makes its button pulse once when shown, the tab buttons do not pulse;
 *   - placing a recipe is done locally (there is no integrated server to send CPacketPlaceRecipe to). */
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

/* redstone components, by item/block id (CreativeTabs.REDSTONE) */
static int is_redstone_item(int id) {
    switch (id) {
    case 23: case 25: case 27: case 28: case 29: case 33: case 46: case 54: case 55: case 63: case 64: case 69:
    case 70: case 71: case 72: case 76: case 77: case 84: case 93: case 94: case 96: case 107: case 123: case 131:
    case 132: case 143: case 146: case 147: case 148: case 149: case 151: case 152: case 154: case 157: case 158:
    case 167: case 193: case 194: case 195: case 196: case 197: case 218: case 331: case 356: case 404: case 410:
        return 1;
    default: return 0;
    }
}

static int recipe_tab_of(int id, int damage) {
    (void)damage;
    if (is_redstone_item(id)) return TAB_REDSTONE;
    const Item *it = item_by_id(id);
    if (it) {
        if (it->kind == ITEM_TOOL || it->kind == ITEM_ARMOR || it->attack_damage > 0.0f) return TAB_EQUIPMENT;
        if (it->kind == ITEM_FOOD) return TAB_MISC;
    }
    if (id > 0 && id < 256) return TAB_BUILDING;
    return TAB_MISC;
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
/* per-recipe state of the lists on the current tab (RecipeList.inBook / canFit / craftable bit sets) */
enum { RF_IN_BOOK = 1, RF_CAN_FIT = 2, RF_CRAFTABLE = 4 };

#define OV_MAX 64
struct RecipeBook {
    CraftState *craft;
    int visible, filtering, narrow;
    int x, y;                  /* panel top left */
    int tab, page, total_pages;
    TextField search;
    int *list;                 /* indices into g_lists shown for the current tab / search / filter */
    int count, cap;
    unsigned char *flags;      /* RF_* per recipe index (crafting_recipe_count entries) */
    int flags_cap;
    int hovered;               /* index into list, or -1 */
    int ghost;                 /* recipe index of the ghost recipe, or -1 */
    int dirty;
    float time;                /* GuiButtonRecipe.time (all buttons advance together) */
    float anim[RB_PER_PAGE];   /* GuiButtonRecipe.animationTime of the buttons of the current page */
    /* GuiRecipeOverlay */
    int ov_visible, ov_x, ov_y, ov_list, ov_n, ov_craftable_n;
    int ov_recipes[OV_MAX];
    float ov_time;
};

/* ---- ItemStack availability (RecipeItemHelper) ---- */
#define RB_MAX_ITEMS 64
typedef struct { int id, damage, count; } Have;
typedef struct { Have h[RB_MAX_ITEMS]; int n; } Contents;

static void contents_add(Contents *c, const ItemStack *st) {
    if (stack_empty(st)) return;
    for (int i = 0; i < c->n; i++)
        if (c->h[i].id == st->id && c->h[i].damage == st->damage) { c->h[i].count += st->count; return; }
    if (c->n < RB_MAX_ITEMS) { c->h[c->n].id = st->id; c->h[c->n].damage = st->damage; c->h[c->n].count = st->count; c->n++; }
}

static void contents_fill(Contents *c, Player *p, CraftState *craft) {
    memset(c, 0, sizeof *c);
    for (int i = 0; i < INV_MAIN; i++) contents_add(c, &p->main[i]);
    contents_add(c, &p->offhand);
    if (craft) for (int i = 0; i < craft->w * craft->h; i++) contents_add(c, &craft->grid[i]);
}

/* takes one item matching any option of ingredient `slot`; returns the id taken or 0 */
static int contents_take(Contents *c, int recipe, int slot) {
    ItemStack opt;
    int options = crafting_recipe_ingredient(recipe, slot, 0, &opt);
    stack_free(&opt);
    for (int o = 0; o < options; o++) {
        crafting_recipe_ingredient(recipe, slot, o, &opt);
        for (int i = 0; i < c->n; i++) {
            if (c->h[i].count <= 0 || c->h[i].id != opt.id) continue;
            if (opt.damage != 0 && c->h[i].damage != opt.damage) continue;
            c->h[i].count--;
            int id = c->h[i].id;
            stack_free(&opt);
            return id;
        }
        stack_free(&opt);
    }
    return 0;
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

/* RecipeItemHelper.canCraft */
static int recipe_has_ingredients(int recipe, Player *p, CraftState *craft) {
    Contents c;
    contents_fill(&c, p, craft);
    int n = crafting_recipe_ingredient_count(recipe);
    if (n <= 0) return 0;
    for (int i = 0; i < n; i++) {
        ItemStack probe;
        if (!crafting_recipe_ingredient(recipe, i, 0, &probe)) { stack_free(&probe); continue; }  /* empty slot */
        stack_free(&probe);
        if (!contents_take(&c, recipe, i)) return 0;
    }
    return 1;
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

static int rl_flags(const RecipeBook *rb, int recipe) { return recipe < rb->flags_cap ? rb->flags[recipe] : 0; }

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
    build_lists();
    int total = crafting_recipe_count();
    if (rb->flags_cap < total) {
        rb->flags = xrealloc(rb->flags, (size_t)total);
        rb->flags_cap = total;
    }
    memset(rb->flags, 0, (size_t)rb->flags_cap);
    char needle[64];
    str_lower_copy(rb->search.text, needle, sizeof needle);
    for (int k = 0; k < g_list_count; k++) {
        RList *l = &g_lists[k];
        if (rb->tab != TAB_SEARCH && l->tab != rb->tab) continue;
        /* RecipeList.updateKnownRecipes + canCraft */
        for (int i = 0; i < l->n; i++) {
            int r = l->recipes[i];
            char reg[192];
            recipe_registry_name(r, reg, sizeof reg);
            int have = recipe_has_ingredients(r, g->player, rb->craft);
            int in_book = adv_recipe_unlocked(reg) || have;
            int fit = in_book && recipe_fits(r, rb->craft);
            rb->flags[r] = (unsigned char)((in_book ? RF_IN_BOOK : 0) | (fit ? RF_CAN_FIT : 0) | (fit && have ? RF_CRAFTABLE : 0));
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
    rb->visible = adv_recipe_book_gui_open();       /* GuiRecipeBook.isVisible = RecipeBook.isGuiOpen */
    rb->filtering = adv_recipe_book_filtering();
    crafting_init();
    return rb;
}

void recipe_book_free(RecipeBook *rb) {
    if (!rb) return;
    if (g_live_book == rb) g_live_book = NULL;
    free(rb->list);
    free(rb->flags);
    free(rb);
}

int recipe_book_visible(const RecipeBook *rb) { return rb && rb->visible; }
int recipe_book_narrow(const RecipeBook *rb) { return rb && rb->narrow; }

int recipe_book_layout(RecipeBook *rb, ContainerScreen *cs, Game *g, int screen_w, int screen_h) {
    rb->narrow = screen_w < 379;
    int x_offset = rb->narrow ? 0 : 86;
    rb->x = (screen_w - RB_W) / 2 - x_offset;
    rb->y = (screen_h - RB_H) / 2;
    textfield_init(&rb->search, rb->x + 25, rb->y + 14, 80, FONT_HEIGHT + 5, 50);
    rb->search.bordered = 0;
    rb->dirty = 1;
    rb->ov_visible = 0;
    (void)cs; (void)g;
    /* GuiRecipeBook.updateScreenPosition */
    return rb->visible && !rb->narrow ? 177 + (screen_w - cs->xsize - 200) / 2 : (screen_w - cs->xsize) / 2;
}

void recipe_book_toggle(RecipeBook *rb, ContainerScreen *cs, Game *g) {
    rb->visible = !rb->visible;
    if (!rb->visible) { rb->ghost = -1; rb->ov_visible = 0; }
    rb_send_settings(rb);
    cs->left = recipe_book_layout(rb, cs, g, g->scaled_width, g->scaled_height);
    cs->top = (g->scaled_height - cs->ysize) / 2;
}

void recipe_book_slot_clicked(RecipeBook *rb, int slot) {
    if (rb && slot <= 9) { rb->ghost = -1; rb->dirty = 1; }
}

void recipe_book_tick(RecipeBook *rb, ContainerScreen *cs, Game *g) {
    (void)cs;
    if (!rb->visible) return;
    textfield_tick(&rb->search);
    if (rb->dirty) rb_update(rb, g);
}

/* ---------------------------------------------------------------- drawing */
static void rb_button_pos(RecipeBook *rb, int i, int *x, int *y) {
    *x = rb->x + 11 + 25 * (i % 5);
    *y = rb->y + 31 + 25 * (i / 5);
}

static void rb_tab_pos(RecipeBook *rb, int t, int *x, int *y) {
    *x = rb->x - 30;
    *y = rb->y + 3 + 27 * t;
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
    if (!rb->visible) return;
    if (rb->dirty) rb_update(rb, g);
    glColor4f(1, 1, 1, 1);
    tex_bind(RB_TEX);
    gui_draw_tex(rb->x, rb->y, 1, 1, RB_W, RB_H);
    /* tabs (GuiButtonRecipeTab: 35x27 at u 153 / 188, v 2) */
    for (int t = 0; t < RB_TAB_COUNT; t++) {
        int tx, ty;
        rb_tab_pos(rb, t, &tx, &ty);
        int selected = t == rb->tab;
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
    if (!plat_key_down(KEY_LCONTROL) && !plat_key_down(KEY_RCONTROL)) rb->time += g->partial;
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
            rb->anim[i] -= g->partial;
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

/* ---------------------------------------------------------------- placing a recipe
 * ContainerPlayer/ContainerWorkbench + RecipeItemHelper on the server; done locally here. */
static ItemStack *find_in_inventory(Player *p, const ItemStack *want) {
    for (int i = 0; i < INV_MAIN; i++) {
        ItemStack *s = &p->main[i];
        if (stack_empty(s) || s->id != want->id) continue;
        if (want->damage != 0 && s->damage != want->damage) continue;
        return s;
    }
    return NULL;
}

/* GuiRecipeBook.placeRecipe / ServerRecipePlacer: empties the grid back into the inventory and lays the recipe
 * out in it, `all` repeating it as often as the inventory allows (capped at a stack).  Returns the number of
 * ingredient slots it could fill, so the server can tell "nothing to place" from a real layout. */
int recipe_place_into_grid(Player *p, CraftState *cst, int recipe, int all) {
    if (!p || !cst) return 0;
    int placed = 0;
    craft_return_grid(cst, p);        /* Container.clearContainer */
    int gw, gh;
    int shaped = crafting_recipe_shape(recipe, &gw, &gh);
    int n = crafting_recipe_ingredient_count(recipe);
    int repeat = 1;
    if (all) {
        /* how many times the recipe fits, capped at a stack */
        repeat = 64;
        for (int i = 0; i < n; i++) {
            ItemStack want;
            if (!crafting_recipe_ingredient(recipe, i, 0, &want)) { stack_free(&want); continue; }
            int total = 0;
            for (int k = 0; k < INV_MAIN; k++)
                if (!stack_empty(&p->main[k]) && p->main[k].id == want.id &&
                    (want.damage == 0 || p->main[k].damage == want.damage)) total += p->main[k].count;
            stack_free(&want);
            if (total < repeat) repeat = total;
        }
        if (repeat < 1) repeat = 1;
    }
    for (int r = 0; r < repeat; r++) {
        for (int i = 0; i < n; i++) {
            int slot;
            if (shaped) {
                int col = i % gw, row = i / gw;
                if (col >= cst->w || row >= cst->h) continue;
                slot = row * cst->w + col;
            } else {
                slot = i;
            }
            if (slot >= cst->w * cst->h) continue;
            int options = crafting_recipe_ingredient(recipe, i, 0, NULL);
            ItemStack *src = NULL, want = stack_make(0, 0, 0);
            for (int o = 0; o < options && !src; o++) {
                stack_free(&want);
                crafting_recipe_ingredient(recipe, i, o, &want);
                src = find_in_inventory(p, &want);
            }
            if (!src) { stack_free(&want); continue; }
            ItemStack *dst = &cst->grid[slot];
            if (!stack_empty(dst) && (dst->id != src->id || dst->damage != src->damage)) { stack_free(&want); continue; }
            if (!stack_empty(dst) && dst->count >= stack_max_size(dst)) { stack_free(&want); continue; }
            if (stack_empty(dst)) st_set(dst, stack_make(src->id, 1, src->damage));
            else dst->count++;
            src->count--;
            st_normalize(src);
            stack_free(&want);
            placed++;
        }
    }
    craft_recompute(cst);
    return placed;
}

static void place_recipe(RecipeBook *rb, ContainerScreen *cs, Game *g, int recipe, int all) {
    recipe_place_into_grid(g->player, rb->craft, recipe, all);
    cs->c.dirty = 1;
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
    } else if (craftable) {
        place_recipe(rb, cs, g, recipe, shift);
    } else {
        rb->ghost = recipe;                           /* the integrated server answers with SPacketPlaceGhostRecipe */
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
    /* tabs */
    for (int t = 0; t < RB_TAB_COUNT; t++) {
        rb_tab_pos(rb, t, &x, &y);
        if (hit(x - (t == rb->tab ? 2 : 0), y, 35, 27, mx, my)) {
            if (rb->tab != t) { rb->tab = t; rb->page = 0; rb->dirty = 1; }
            gui_play_click();
            return 1;
        }
    }
    /* clicks inside the panel are swallowed so they do not reach the container slots */
    return hit(rb->x, rb->y, RB_W, RB_H, mx, my);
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
int recipe_book_overlay_open(RecipeBook *rb, int *x, int *y, int *n) {
    if (x) *x = rb->ov_x;
    if (y) *y = rb->ov_y;
    if (n) *n = rb->ov_n;
    return rb->ov_visible;
}

/* NetHandlerPlayClient.handlePlaceGhostRecipe -> GuiRecipeBook.setupGhostRecipe (recipe = crafting recipe index) */
void recipe_book_server_ghost(int recipe) {
    if (!g_live_book || recipe < 0 || recipe >= crafting_recipe_count()) return;
    g_live_book->ghost = recipe;
}
