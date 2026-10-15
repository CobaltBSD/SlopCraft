/* crafting.c - CraftingManager (JSON recipes + every dynamic IRecipe: armor dyes, book/map cloning (maps.c), map
 * extending (maps.c), fireworks, repair, tipped arrows, banner duplicate / add pattern, shield decoration, shulker box
 * colouring), FurnaceRecipes, TileEntityFurnace fuel + ticking. */
#include "crafting.h"
#include "mods_reg.h"   /* the Lua mods' brewing, potion types and enchantments */
#include "assets.h"
#include "util.h"
#include "blocks_internal.h"
#include <stdlib.h>
#include <string.h>

Nbt *tile_get(World *w, int x, int y, int z);
Nbt *tile_get_or_create(World *w, int x, int y, int z);
void furnace_set_lit(World *w, int x, int y, int z, int lit);
void tile_put_back(World *w, int x, int y, int z, Nbt *t);   /* tileentity.c */
Nbt *nbt_clone(const Nbt *t);
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);
/* maps.c: RecipeBookCloning / RecipesMapCloning / RecipesMapExtending (registered before the JSON recipes) */
int  maps_crafting_match(const ItemStack *grid, int w, int h, ItemStack *out);
int  potion_is_valid(int potion);                                            /* potion.c: Potion.getPotionById != null */
const char *potion_type_canonical(const char *name, char *out, size_t n);   /* potion.c: PotionType registry name */
int  maps_crafting_remaining(const ItemStack *grid, int w, int h, ItemStack *remaining);

#define WILDCARD 32767

/* ------------------------------------------------------------------ recipe storage */
typedef struct { short id, data; } IngOpt;
/* count 0 = Ingredient.EMPTY; ore: the ore dictionary name a mod's "ore:x" ingredient was made from, so an item
 * registered under it later (another front end's, after the recipes were built) is accepted too, as Forge's
 * OreIngredient reads the live list */
typedef struct { int count; IngOpt *opts; char *ore; } Ingredient;

typedef struct {
    int shaped;
    int w, h;                 /* shaped only */
    int n;                    /* ingredient count */
    Ingredient *ing;
    ItemStack result;
    char *name;
} Recipe;

static Recipe *g_recipes;
static int g_recipe_count, g_recipe_cap, g_loaded;
static void resolve_all_pending(void);   /* a mod's recipes, after vanilla's (below) */

/* ShapedRecipes.deserializeItem; returns 0 on failure */
static int parse_item(const JVal *o, int with_count, short *id, short *data, int *count) {
    if (!o || o->type != J_OBJ) return 0;
    const char *name = json_str(o, "item", NULL);
    if (!name) return 0;
    const Item *it = item_by_name(name);
    if (!it || it->id == 0) return 0;
    if (it->cls->has_subtypes(it) && !json_get(o, "data")) return 0;
    *id = (short)it->id;
    *data = (short)json_num(o, "data", 0);
    if (count) *count = with_count ? (int)json_num(o, "count", 1) : 1;
    return 1;
}

static int parse_ingredient(const JVal *v, Ingredient *out) {
    memset(out, 0, sizeof *out);
    if (!v) return 0;
    if (v->type == J_OBJ) {
        out->opts = xcalloc(1, sizeof(IngOpt));
        if (!parse_item(v, 0, &out->opts[0].id, &out->opts[0].data, NULL)) { free(out->opts); out->opts = NULL; return 0; }
        out->count = 1;
        return 1;
    }
    if (v->type == J_ARR && v->count > 0) {
        out->opts = xcalloc((size_t)v->count, sizeof(IngOpt));
        for (int i = 0; i < v->count; i++) {
            if (!parse_item(v->items[i], 0, &out->opts[i].id, &out->opts[i].data, NULL)) { free(out->opts); out->opts = NULL; return 0; }
        }
        out->count = v->count;
        return 1;
    }
    return 0;
}

static void free_recipe(Recipe *r) {
    for (int i = 0; i < r->n; i++) { free(r->ing[i].opts); free(r->ing[i].ore); }
    free(r->ing);
    free(r->name);
    memset(r, 0, sizeof *r);
}

static int parse_shaped(const JVal *root, Recipe *r) {
    const JVal *pat = json_get(root, "pattern"), *key = json_get(root, "key");
    if (!pat || pat->type != J_ARR || pat->count < 1 || pat->count > 3 || !key || key->type != J_OBJ) return 0;
    char rows[3][4];
    int width = -1;
    for (int i = 0; i < pat->count; i++) {
        const JVal *s = pat->items[i];
        if (!s || s->type != J_STR || strlen(s->str) > 3) return 0;
        if (width >= 0 && (int)strlen(s->str) != width) return 0;
        width = (int)strlen(s->str);
        snprintf(rows[i], sizeof rows[i], "%s", s->str);
    }
    /* ShapedRecipes.shrink */
    int first = 1 << 30, last = 0, top = 0, bottom_empty = 0, nrows = pat->count;
    for (int i = 0; i < nrows; i++) {
        int f = 0, l;
        while (rows[i][f] == ' ') f++;
        for (l = (int)strlen(rows[i]) - 1; l >= 0 && rows[i][l] == ' '; l--) {}
        if (f < first) first = f;
        if (l > last) last = l;
        if (l < 0) {
            if (top == i) top++;
            bottom_empty++;
            continue;
        }
        bottom_empty = 0;
    }
    if (nrows == bottom_empty) return 0;
    int h = nrows - bottom_empty - top, w = last + 1 - first;
    if (w <= 0 || h <= 0) return 0;
    r->shaped = 1;
    r->w = w;
    r->h = h;
    r->n = w * h;
    r->ing = xcalloc((size_t)r->n, sizeof(Ingredient));
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            char c = rows[y + top][x + first];
            if (c == ' ') continue;
            char k[2] = {c, 0};
            const JVal *iv = json_get(key, k);
            if (!iv || !parse_ingredient(iv, &r->ing[x + y * w])) return 0;
        }
    }
    return 1;
}

static int parse_shapeless(const JVal *root, Recipe *r) {
    const JVal *ings = json_get(root, "ingredients");
    if (!ings || ings->type != J_ARR || ings->count < 1 || ings->count > 9) return 0;
    r->shaped = 0;
    r->n = ings->count;
    r->ing = xcalloc((size_t)r->n, sizeof(Ingredient));
    for (int i = 0; i < ings->count; i++)
        if (!parse_ingredient(ings->items[i], &r->ing[i])) return 0;
    return 1;
}

static void visit_recipe(void *ctx, const char *path) {
    (void)ctx;
    size_t l = strlen(path);
    if (l < 5 || strcmp(path + l - 5, ".json")) return;
    size_t len;
    char *text = (char *)assets_load("minecraft", path, &len);
    if (!text) return;
    JVal *root = json_parse(text);
    free(text);
    if (!root) return;
    Recipe r;
    memset(&r, 0, sizeof r);
    const char *type = json_str(root, "type", "");
    int ok = 0;
    if (!strcmp(type, "crafting_shaped")) ok = parse_shaped(root, &r);
    else if (!strcmp(type, "crafting_shapeless")) ok = parse_shapeless(root, &r);
    if (ok) {
        short id, data;
        int count;
        if (parse_item(json_get(root, "result"), 1, &id, &data, &count)) r.result = stack_make(id, count, data);
        else ok = 0;
    }
    json_free(root);
    if (!ok) { free_recipe(&r); return; }
    r.name = xstrdup(path);
    if (g_recipe_count == g_recipe_cap) {
        g_recipe_cap = g_recipe_cap ? g_recipe_cap * 2 : 256;
        g_recipes = xrealloc(g_recipes, sizeof(Recipe) * (size_t)g_recipe_cap);
    }
    g_recipes[g_recipe_count++] = r;
}

int crafting_init(void) {
    if (g_loaded) return g_recipe_count;
    g_loaded = 1;
    assets_list("minecraft", "recipes/", visit_recipe, NULL);
    /* CraftingManager.parseJsonRecipes walks the jar's recipes folder through a zip FileSystem (JDK 8 ZipFileSystem),
     * whose directory listing is the reverse of the jar's entry order, so CraftingManager.REGISTRY ids run backwards
     * through the jar: recipe index i here is REGISTRY id 11 + i (after the 11 special recipes). That order decides
     * which recipe matches first, the recipe book's lists, the saved recipeBook lists and the network recipe ids.
     * Checked against vanilla-written playerdata: its recipeBook "recipes" list is in exactly this order. */
    for (int i = 0, j = g_recipe_count - 1; i < j; i++, j--) {
        Recipe t = g_recipes[i];
        g_recipes[i] = g_recipes[j];
        g_recipes[j] = t;
    }
    log_info("loaded %d crafting recipes", g_recipe_count);
    resolve_all_pending();            /* a mod's, after vanilla's */
    return g_recipe_count;
}

/* ------------------------------------------------------------------ matching */
static int ing_apply(const Ingredient *in, const ItemStack *s) {
    if (in->count == 0) return stack_empty(s);
    if (stack_empty(s)) return 0;
    for (int i = 0; i < in->count; i++) {
        if (in->opts[i].id != s->id) continue;
        if (in->opts[i].data == WILDCARD || in->opts[i].data == s->damage) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ what a mod adds
 * Recipes, smelting and the ore dictionary a mod registers (crafting.h). Kept as names until crafting_init has
 * run - a mod registers them while it loads, before the item registry is final - and resolved then, appended
 * after vanilla's recipes. Vanilla's own lists are never touched, so with no mod loaded nothing here exists. */
typedef struct { char *ore, *item; } OreEntry;
static OreEntry *g_ores;
static int g_ore_count, g_ore_cap;

void (*g_oredict_added_hook)(const char *ore, const char *item);
static int resolve_item(const char *spec, short *id, short *data);

void oredict_register(const char *ore, const char *item) {
    if (!ore || !item || !ore[0] || !item[0]) return;
    for (int i = 0; i < g_ore_count; i++)
        if (!strcmp(g_ores[i].ore, ore) && !strcmp(g_ores[i].item, item)) return;
    if (g_ore_count == g_ore_cap) {
        g_ore_cap = g_ore_cap ? g_ore_cap * 2 : 32;
        g_ores = xrealloc(g_ores, sizeof *g_ores * (size_t)g_ore_cap);
    }
    g_ores[g_ore_count].ore = xstrdup(ore);
    g_ores[g_ore_count].item = xstrdup(item);
    g_ore_count++;
    /* the recipes already built that take this name take the new item too */
    for (int r = 0; g_loaded && r < g_recipe_count; r++)
        for (int k = 0; k < g_recipes[r].n; k++) {
            Ingredient *in = &g_recipes[r].ing[k];
            short id, data;
            if (!in->ore || strcmp(in->ore, ore) || !resolve_item(item, &id, &data)) continue;
            in->opts = xrealloc(in->opts, sizeof *in->opts * (size_t)(in->count + 1));
            in->opts[in->count].id = id;
            in->opts[in->count].data = data;
            in->count++;
        }
    if (g_oredict_added_hook) g_oredict_added_hook(ore, item);
}

int oredict_size(void) { return g_ore_count; }

int oredict_at(int i, const char **ore, const char **item) {
    if (i < 0 || i >= g_ore_count) return 0;
    *ore = g_ores[i].ore;
    *item = g_ores[i].item;
    return 1;
}

int oredict_count(const char *ore) {
    int n = 0;
    for (int i = 0; i < g_ore_count; i++) if (!strcmp(g_ores[i].ore, ore)) n++;
    return n;
}

const char *oredict_entry(const char *ore, int k) {
    for (int i = 0; i < g_ore_count; i++)
        if (!strcmp(g_ores[i].ore, ore) && k-- == 0) return g_ores[i].item;
    return NULL;
}

int oredict_names_of(const char *item, const char **out, int max) {
    int n = 0;
    for (int i = 0; i < g_ore_count && n < max; i++) {
        int seen = 0;
        if (strcmp(g_ores[i].item, item)) continue;
        for (int j = 0; j < n; j++) if (!strcmp(out[j], g_ores[i].ore)) seen = 1;
        if (!seen) out[n++] = g_ores[i].ore;
    }
    return n;
}

/* "name" / "name@meta" -> id and damage (WILDCARD when no meta is given); 0 when the item does not exist */
static int resolve_item(const char *spec, short *id, short *data) {
    char name[160];
    const char *at = strchr(spec, '@');
    size_t n = at ? (size_t)(at - spec) : strlen(spec);
    const Item *it;
    if (n >= sizeof name) return 0;
    memcpy(name, spec, n);
    name[n] = 0;
    it = item_by_name(name);
    if (!it || it->id == 0) return 0;
    *id = (short)it->id;
    *data = at ? (short)atoi(at + 1) : (short)WILDCARD;
    return 1;
}

/* an ingredient: "" is the empty cell, "ore:x" every item under that name, anything else one item */
static int resolve_ingredient(const char *spec, Ingredient *out) {
    memset(out, 0, sizeof *out);
    if (!spec || !spec[0]) return 1;
    if (!strncmp(spec, "ore:", 4)) {
        int n = oredict_count(spec + 4), k = 0;
        if (n == 0) return 0;
        out->opts = xcalloc((size_t)n, sizeof(IngOpt));
        for (int i = 0; i < n; i++)
            if (resolve_item(oredict_entry(spec + 4, i), &out->opts[k].id, &out->opts[k].data)) k++;
        out->count = k;
        if (!k) { free(out->opts); out->opts = NULL; return 0; }
        out->ore = xstrdup(spec + 4);
        return 1;
    }
    out->opts = xcalloc(1, sizeof(IngOpt));
    if (!resolve_item(spec, &out->opts[0].id, &out->opts[0].data)) { free(out->opts); out->opts = NULL; return 0; }
    out->count = 1;
    return 1;
}

/* index: where it went in g_recipes once resolved, -1 before that or when it was dropped */
typedef struct { int shaped, w, h, n, count; char *result; char **cells; int index; } PendingRecipe;
static PendingRecipe *g_pending;
static int g_pending_count, g_pending_cap;

static void resolve_pending(PendingRecipe *p) {
    Recipe r;
    short id, data;
    memset(&r, 0, sizeof r);
    r.shaped = p->shaped;
    r.w = p->w;
    r.h = p->h;
    r.n = p->n;
    r.ing = xcalloc((size_t)p->n, sizeof(Ingredient));
    for (int i = 0; i < p->n; i++)
        if (!resolve_ingredient(p->cells[i], &r.ing[i])) {
            log_warn("mods: a recipe for %s names \"%s\", which is no item: dropped", p->result, p->cells[i]);
            free_recipe(&r);
            return;
        }
    if (!resolve_item(p->result, &id, &data)) {
        log_warn("mods: a recipe makes \"%s\", which is no item: dropped", p->result);
        free_recipe(&r);
        return;
    }
    p->index = g_recipe_count;
    r.result = stack_make(id, p->count, data == WILDCARD ? 0 : data);
    {
        /* Forge names a recipe "<mod>:<name>"; the result's name is that, numbered when it has more than one */
        char nm[200];
        int dup = 0;
        const char *at = strchr(p->result, '@');
        snprintf(nm, sizeof nm, "%.*s", at ? (int)(at - p->result) : (int)strlen(p->result), p->result);
        if (!strchr(nm, ':')) { char t[200]; snprintf(t, sizeof t, "minecraft:%s", nm); snprintf(nm, sizeof nm, "%s", t); }
        for (int i = 0; i < g_recipe_count; i++)
            if (g_recipes[i].name && !strncmp(g_recipes[i].name, nm, strlen(nm))) dup++;
        if (dup) { char t[200]; snprintf(t, sizeof t, "%s_%d", nm, dup + 1); snprintf(nm, sizeof nm, "%s", t); }
        r.name = xstrdup(nm);
    }
    if (g_recipe_count == g_recipe_cap) {
        g_recipe_cap = g_recipe_cap ? g_recipe_cap * 2 : 256;
        g_recipes = xrealloc(g_recipes, sizeof(Recipe) * (size_t)g_recipe_cap);
    }
    g_recipes[g_recipe_count++] = r;
}

static int add_pending(int shaped, int w, int h, int n, const char *result, int count, const char *const *cells,
                       const char **err) {
    PendingRecipe p;
    if (!result || !result[0]) { *err = "a recipe needs a result"; return 0; }
    if (count < 1 || count > 64) { *err = "a recipe's count must be 1..64"; return 0; }
    if (n < 1 || n > 9) { *err = "a recipe takes 1 to 9 ingredients"; return 0; }
    p.shaped = shaped;
    p.w = w;
    p.h = h;
    p.n = n;
    p.count = count;
    p.index = -1;
    p.result = xstrdup(result);
    p.cells = xcalloc((size_t)n, sizeof(char *));
    for (int i = 0; i < n; i++) p.cells[i] = xstrdup(cells[i] ? cells[i] : "");
    if (g_pending_count == g_pending_cap) {
        g_pending_cap = g_pending_cap ? g_pending_cap * 2 : 16;
        g_pending = xrealloc(g_pending, sizeof *g_pending * (size_t)g_pending_cap);
    }
    g_pending[g_pending_count++] = p;
    if (g_loaded) resolve_pending(&g_pending[g_pending_count - 1]);   /* the table is already built: now */
    return 1;
}

int crafting_add_shaped(const char *result, int count, int w, int h, const char *const *cells, const char **err) {
    if (w < 1 || w > 3 || h < 1 || h > 3) { *err = "a shaped recipe is 1..3 by 1..3"; return 0; }
    return add_pending(1, w, h, w * h, result, count, cells, err);
}

int crafting_add_shapeless(const char *result, int count, const char *const *ingredients, int n, const char **err) {
    for (int i = 0; i < n; i++) if (!ingredients[i] || !ingredients[i][0]) { *err = "a shapeless ingredient cannot be empty"; return 0; }
    return add_pending(0, n, 1, n, result, count, ingredients, err);
}

int crafting_mod_recipe_at(int i, int *shaped, int *w, int *h, int *n, const char **result, int *count,
                           const char *const **cells) {
    if (i < 0 || i >= g_pending_count) return 0;
    const PendingRecipe *p = &g_pending[i];
    *shaped = p->shaped; *w = p->w; *h = p->h; *n = p->n;
    *result = p->result; *count = p->count;
    *cells = (const char *const *)p->cells;
    return 1;
}

static int recipe_matches(const Recipe *r, const ItemStack *grid, int w, int h);

int crafting_mod_recipe_match(int i, const ItemStack *grid, int w, int h, ItemStack *out) {
    crafting_init();
    if (out) *out = stack_make(0, 0, 0);
    if (i < 0 || i >= g_pending_count || w < 1 || h < 1 || w > 3 || h > 3) return 0;
    int k = g_pending[i].index;
    if (k < 0 || k >= g_recipe_count || !recipe_matches(&g_recipes[k], grid, w, h)) return 0;
    if (out) *out = stack_copy(&g_recipes[k].result);
    return 1;
}

/* called at the end of crafting_init: every pending recipe, in the order it was added */
static void resolve_all_pending(void) {
    for (int i = 0; i < g_pending_count; i++) resolve_pending(&g_pending[i]);
    if (g_pending_count) log_info("mods: %d crafting recipe(s) added by mods", g_pending_count);
}

typedef struct { char *input, *output; int count; float xp; } ModSmelt;
static ModSmelt *g_msmelt;
static int g_msmelt_count, g_msmelt_cap;

int crafting_add_smelting(const char *input, const char *output, int count, float xp, const char **err) {
    if (!input || !input[0] || !output || !output[0]) { *err = "smelting needs an input and an output"; return 0; }
    if (count < 1 || count > 64) { *err = "a smelting count must be 1..64"; return 0; }
    if (g_msmelt_count == g_msmelt_cap) {
        g_msmelt_cap = g_msmelt_cap ? g_msmelt_cap * 2 : 16;
        g_msmelt = xrealloc(g_msmelt, sizeof *g_msmelt * (size_t)g_msmelt_cap);
    }
    g_msmelt[g_msmelt_count].input = xstrdup(input);
    g_msmelt[g_msmelt_count].output = xstrdup(output);
    g_msmelt[g_msmelt_count].count = count;
    g_msmelt[g_msmelt_count].xp = xp;
    g_msmelt_count++;
    return 1;
}

int crafting_smelting_at(int i, const char **input, const char **output, int *count, float *xp) {
    if (i < 0 || i >= g_msmelt_count) return 0;
    *input = g_msmelt[i].input;
    *output = g_msmelt[i].output;
    *count = g_msmelt[i].count;
    *xp = g_msmelt[i].xp;
    return 1;
}

/* FurnaceRecipes after vanilla's table: a mod's input, resolved on each look-up (a handful of entries) */
static const ModSmelt *find_mod_smelt(const ItemStack *in, short *out_id, short *out_data) {
    for (int i = 0; i < g_msmelt_count; i++) {
        Ingredient ing;
        int ok;
        if (!resolve_ingredient(g_msmelt[i].input, &ing)) continue;
        ok = ing_apply(&ing, in);
        free(ing.opts);
        free(ing.ore);
        if (ok && resolve_item(g_msmelt[i].output, out_id, out_data)) {
            if (*out_data == WILDCARD) *out_data = 0;
            return &g_msmelt[i];
        }
    }
    return NULL;
}

void crafting_mods_clear(void) {
    for (int i = 0; i < g_ore_count; i++) { free(g_ores[i].ore); free(g_ores[i].item); }
    free(g_ores);
    g_ores = NULL;
    g_ore_count = g_ore_cap = 0;
    for (int i = 0; i < g_pending_count; i++) {
        for (int k = 0; k < g_pending[i].n; k++) free(g_pending[i].cells[k]);
        free(g_pending[i].cells);
        free(g_pending[i].result);
    }
    free(g_pending);
    g_pending = NULL;
    g_pending_count = g_pending_cap = 0;
    for (int i = 0; i < g_msmelt_count; i++) { free(g_msmelt[i].input); free(g_msmelt[i].output); }
    free(g_msmelt);
    g_msmelt = NULL;
    g_msmelt_count = g_msmelt_cap = 0;
}

static const ItemStack *grid_at(const ItemStack *grid, int w, int h, int col, int row) {
    static const ItemStack empty;
    if (col < 0 || row < 0 || col >= w || row >= h) return &empty;
    return &grid[row * w + col];
}

static int shaped_check(const Recipe *r, const ItemStack *grid, int gw, int gh, int ox, int oy, int mirror) {
    static const Ingredient EMPTY_ING;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            int k = i - ox, m = j - oy;
            const Ingredient *in = &EMPTY_ING;
            if (k >= 0 && m >= 0 && k < r->w && m < r->h)
                in = mirror ? &r->ing[r->w - k - 1 + m * r->w] : &r->ing[k + m * r->w];
            if (!ing_apply(in, grid_at(grid, gw, gh, i, j))) return 0;
        }
    }
    return 1;
}

static int recipe_matches(const Recipe *r, const ItemStack *grid, int w, int h) {
    if (r->shaped) {
        for (int i = 0; i <= 3 - r->w; i++)
            for (int j = 0; j <= 3 - r->h; j++)
                if (shaped_check(r, grid, w, h, i, j, 1) || shaped_check(r, grid, w, h, i, j, 0)) return 1;
        return 0;
    }
    int used[9] = {0};
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            const ItemStack *s = &grid[row * w + col];
            if (stack_empty(s)) continue;
            int found = 0;
            for (int k = 0; k < r->n; k++) {
                if (used[k] || !ing_apply(&r->ing[k], s)) continue;
                used[k] = 1;
                found = 1;
                break;
            }
            if (!found) return 0;
        }
    }
    for (int k = 0; k < r->n; k++) if (!used[k]) return 0;
    return 1;
}

/* RecipeRepairItem */
static int repair_match(const ItemStack *grid, int n, ItemStack *out) {
    const ItemStack *list[2];
    int count = 0;
    for (int i = 0; i < n; i++) {
        const ItemStack *s = &grid[i];
        if (stack_empty(s)) continue;
        if (count >= 2) return 0;
        list[count++] = s;
        if (count <= 1) continue;
        const Item *it = item_by_id(list[0]->id);
        if (s->id == list[0]->id && list[0]->count == 1 && s->count == 1 && it && it->max_damage > 0 && !it->has_subtypes) continue;
        return 0;
    }
    if (count != 2) return 0;
    if (out) {
        const Item *it = item_by_id(list[0]->id);
        int a = it->max_damage - list[0]->damage, b = it->max_damage - list[1]->damage;
        int total = a + b + it->max_damage * 5 / 100;
        int dmg = it->max_damage - total;
        if (dmg < 0) dmg = 0;
        *out = stack_make(list[0]->id, 1, dmg);
    }
    return 1;
}

/* ------------------------------------------------------------------ dynamic IRecipe classes
 * Each matcher returns 1 when IRecipe.matches is true and then writes getCraftingResult into *out (may be empty). */
enum { IT_DYE = 351, IT_BANNER = 425, IT_SHIELD = 442, IT_GUNPOWDER = 289, IT_FIREWORK_CHARGE = 402, IT_PAPER = 339,
       IT_GLOWSTONE_DUST = 348, IT_DIAMOND = 264, IT_FIRE_CHARGE = 385, IT_FEATHER = 288, IT_GOLD_NUGGET = 371,
       IT_SKULL = 397, IT_FIREWORKS = 401, IT_ARROW = 262, IT_TIPPED_ARROW = 440, IT_LINGERING_POTION = 441,
       IT_SHULKER_FIRST = 219, IT_SHULKER_LAST = 234 };

/* EnumDyeColor.byDyeDamage(d).colorValue (d = dye item damage; out of range -> BLACK like DYE_DMG_LOOKUP[0]) */
static const int DYE_COLOR_VALUE[16] = {
    0x1D1D21, 11546150, 6192150, 8606770, 3949738, 8991416, 1481884, 0x9D9D97,
    4673362, 15961002, 8439583, 16701501, 3847130, 13061821, 16351261, 0xF9FFFE,
};
/* ItemDye.DYE_COLORS (firework colours), indexed by dye damage & 15 */
static const int FIREWORK_DYE_COLORS[16] = {
    0x1E1B1B, 11743532, 3887386, 5320730, 2437522, 8073150, 2651799, 0xABABAB,
    0x434343, 14188952, 4312372, 14602026, 6719955, 12801229, 15435844, 0xF0F0F0,
};
static int dye_dmg(int d) { return d >= 0 && d < 16 ? d : 0; }

static Nbt *sub_compound(const ItemStack *s, const char *name) {   /* ItemStack.getSubCompound */
    Nbt *t = s->tag ? nbt_get(s->tag, name) : NULL;
    return t && t->type == TAG_COMPOUND ? t : NULL;
}
static Nbt *sub_compound_create(ItemStack *s, const char *name) {   /* ItemStack.getOrCreateSubCompound */
    if (!s->tag) s->tag = nbt_new(TAG_COMPOUND, "tag");
    Nbt *t = sub_compound(s, name);
    return t ? t : nbt_add(s->tag, nbt_new(TAG_COMPOUND, name));
}
static int banner_patterns(const ItemStack *s) {                    /* TileEntityBanner.getPatterns(stack) */
    Nbt *b = sub_compound(s, "BlockEntityTag");
    Nbt *p = b ? nbt_get(b, "Patterns") : NULL;
    return p && p->type == TAG_LIST ? p->count : 0;
}
static int is_leather_armor(int id) { return id >= 298 && id <= 301; }
static int is_shulker_box(int id) { return id >= IT_SHULKER_FIRST && id <= IT_SHULKER_LAST; }

/* RecipesArmorDyes */
static int sp_armor_dye(const ItemStack *grid, int n, ItemStack *out) {
    int armor = -1, dyes = 0;
    for (int i = 0; i < n; i++) {
        const ItemStack *s = &grid[i];
        if (stack_empty(s)) continue;
        if (item_by_id(s->id) && item_by_id(s->id)->kind == ITEM_ARMOR) {
            if (is_leather_armor(s->id) && armor < 0) { armor = i; continue; }
            return 0;
        }
        if (s->id == IT_DYE) { dyes++; continue; }
        return 0;
    }
    if (armor < 0 || dyes == 0) return 0;
    if (!out) return 1;
    int rgb[3] = {0, 0, 0}, total_max = 0, count = 0;
    ItemStack r = stack_copy(&grid[armor]);
    r.count = 1;
    Nbt *disp = sub_compound(&grid[armor], "display");
    Nbt *col = disp ? nbt_get(disp, "color") : NULL;
    if (col && col->type == TAG_INT) {                                 /* ItemArmor.hasColor */
        int c = (int)col->v.i;
        float f2 = (float)(c >> 16 & 255) / 255.0f, f = (float)(c >> 8 & 255) / 255.0f, f3 = (float)(c & 255) / 255.0f;
        float m = f2 > f ? f2 : f;
        m = m > f3 ? m : f3;
        total_max = (int)((float)total_max + m * 255.0f);
        rgb[0] = (int)((float)rgb[0] + f2 * 255.0f);
        rgb[1] = (int)((float)rgb[1] + f * 255.0f);
        rgb[2] = (int)((float)rgb[2] + f3 * 255.0f);
        count++;
    }
    for (int i = 0; i < n; i++) {
        if (stack_empty(&grid[i]) || grid[i].id != IT_DYE) continue;
        int v = DYE_COLOR_VALUE[dye_dmg(grid[i].damage)];
        int a = (int)((float)(v >> 16 & 255) / 255.0f * 255.0f), b = (int)((float)(v >> 8 & 255) / 255.0f * 255.0f),
            c = (int)((float)(v & 255) / 255.0f * 255.0f);
        int m = a > b ? a : b;
        total_max += m > c ? m : c;
        rgb[0] += a; rgb[1] += b; rgb[2] += c;
        count++;
    }
    int r0 = rgb[0] / count, g0 = rgb[1] / count, b0 = rgb[2] / count;
    float avg_max = (float)total_max / (float)count;
    int mx = r0 > g0 ? r0 : g0;
    float fmx = (float)(mx > b0 ? mx : b0);
    r0 = (int)((float)r0 * avg_max / fmx);
    g0 = (int)((float)g0 * avg_max / fmx);
    b0 = (int)((float)b0 * avg_max / fmx);
    nbt_set_int(sub_compound_create(&r, "display"), TAG_INT, "color", (((r0 << 8) + g0) << 8) + b0);   /* ItemArmor.setColor */
    *out = r;
    return 1;
}

/* RecipeFireworks */
static int sp_fireworks(const ItemStack *grid, int n, ItemStack *out) {
    int paper = 0, gunpowder = 0, dye = 0, charge = 0, effect = 0, shape = 0;
    for (int i = 0; i < n; i++) {
        const ItemStack *s = &grid[i];
        if (stack_empty(s)) continue;
        switch (s->id) {
        case IT_GUNPOWDER: gunpowder++; break;
        case IT_FIREWORK_CHARGE: charge++; break;
        case IT_DYE: dye++; break;
        case IT_PAPER: paper++; break;
        case IT_GLOWSTONE_DUST: case IT_DIAMOND: effect++; break;
        case IT_FIRE_CHARGE: case IT_FEATHER: case IT_GOLD_NUGGET: case IT_SKULL: shape++; break;
        default: return 0;
        }
    }
    effect += dye + shape;
    if (gunpowder > 3 || paper > 1) return 0;
    ItemStack r = stack_make(0, 0, 0);
    if (gunpowder >= 1 && paper == 1 && effect == 0) {                 /* rocket */
        r = stack_make(IT_FIREWORKS, 3, 0);
        Nbt *fw = nbt_new(TAG_COMPOUND, "Fireworks");
        if (charge > 0) {
            Nbt *list = nbt_new(TAG_LIST, "Explosions");
            list->list_type = TAG_COMPOUND;
            for (int i = 0; i < n; i++) {
                Nbt *e = grid[i].id == IT_FIREWORK_CHARGE ? sub_compound(&grid[i], "Explosion") : NULL;
                if (!stack_empty(&grid[i]) && e) nbt_add(list, nbt_clone(e));
            }
            nbt_add(fw, list);
        }
        nbt_set_int(fw, TAG_BYTE, "Flight", (int8_t)gunpowder);
        r.tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_add(r.tag, fw);
    } else if (gunpowder == 1 && paper == 0 && charge == 0 && dye > 0 && shape <= 1) {   /* star */
        r = stack_make(IT_FIREWORK_CHARGE, 1, 0);
        Nbt *ex = nbt_new(TAG_COMPOUND, "Explosion");
        int type = 0, colors[9], nc = 0;
        for (int i = 0; i < n; i++) {
            const ItemStack *s = &grid[i];
            if (stack_empty(s)) continue;
            switch (s->id) {
            case IT_DYE: if (nc < 9) colors[nc++] = FIREWORK_DYE_COLORS[s->damage & 15]; break;
            case IT_GLOWSTONE_DUST: nbt_set_int(ex, TAG_BYTE, "Flicker", 1); break;
            case IT_DIAMOND: nbt_set_int(ex, TAG_BYTE, "Trail", 1); break;
            case IT_FIRE_CHARGE: type = 1; break;
            case IT_FEATHER: type = 4; break;
            case IT_GOLD_NUGGET: type = 2; break;
            case IT_SKULL: type = 3; break;
            default: break;
            }
        }
        Nbt *ca = nbt_new(TAG_INT_ARRAY, "Colors");
        ca->count = nc;
        ca->ints = xmalloc(sizeof(int32_t) * (size_t)(nc + 1));
        for (int i = 0; i < nc; i++) ca->ints[i] = colors[i];
        nbt_add(ex, ca);
        nbt_set_int(ex, TAG_BYTE, "Type", (int8_t)type);
        r.tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_add(r.tag, ex);
    } else if (gunpowder == 0 && paper == 0 && charge == 1 && dye > 0 && dye == effect) {   /* fade colours */
        int colors[9], nc = 0, src = -1;
        for (int i = 0; i < n; i++) {
            const ItemStack *s = &grid[i];
            if (stack_empty(s)) continue;
            if (s->id == IT_DYE) { if (nc < 9) colors[nc++] = FIREWORK_DYE_COLORS[s->damage & 15]; }
            else if (s->id == IT_FIREWORK_CHARGE) src = i;
        }
        if (src < 0 || !grid[src].tag) return 0;                       /* resultItem has no tag compound */
        r = stack_copy(&grid[src]);
        r.count = 1;
        /* getCompoundTag("Explosion") never returns null; without an Explosion compound the FadeColors land on a
         * detached compound, so the result is an unchanged copy of the star */
        Nbt *ex = sub_compound(&r, "Explosion");
        if (ex) {
            Nbt *ca = nbt_new(TAG_INT_ARRAY, "FadeColors");
            ca->count = nc;
            ca->ints = xmalloc(sizeof(int32_t) * (size_t)(nc + 1));
            for (int i = 0; i < nc; i++) ca->ints[i] = colors[i];
            nbt_add(ex, ca);
        }
    } else {
        return 0;
    }
    if (out) *out = r; else stack_free(&r);
    return 1;
}

/* RecipeTippedArrow: exactly a 3x3 grid, lingering potion in the centre, arrows elsewhere */
static int sp_tipped_arrow(const ItemStack *grid, int w, int h, ItemStack *out) {
    if (w != 3 || h != 3) return 0;
    for (int i = 0; i < 9; i++) {
        if (stack_empty(&grid[i])) return 0;
        if (grid[i].id != (i == 4 ? IT_LINGERING_POTION : IT_ARROW)) return 0;
    }
    if (!out) return 1;
    ItemStack r = stack_make(IT_TIPPED_ARROW, 8, 0);
    const Nbt *pt = grid[4].tag;
    /* PotionUtils.addPotionToItemStack(getPotionFromItem): the Potion string through PotionType's registry, so
     * "Swiftness" becomes "minecraft:swiftness" and an unknown name is left out (EMPTY) */
    char pname[160];
    potion_type_canonical(pt ? nbt_string(pt, "Potion", NULL) : NULL, pname, sizeof pname);
    if (strcmp(pname, "minecraft:empty")) {
        r.tag = nbt_new(TAG_COMPOUND, "tag");
        nbt_set_string(r.tag, "Potion", pname);
    }
    /* appendEffects(getFullEffectsFromItem): each CustomPotionEffects compound read by
     * PotionEffect.readCustomPotionEffectFromNBT (an unknown Id is dropped, a negative Amplifier is 0, ShowParticles
     * defaults to true) and written back by writeCustomPotionEffectToNBT */
    const Nbt *eff = pt ? nbt_get(pt, "CustomPotionEffects") : NULL;
    Nbt *list = NULL;
    for (int i = 0; eff && eff->type == TAG_LIST && i < eff->count; i++) {
        const Nbt *c = eff->children[i];
        if (c->type != TAG_COMPOUND) continue;
        int id = (int8_t)nbt_int(c, "Id", 0);
        if (!potion_is_valid(id)) continue;
        int amp = (int8_t)nbt_int(c, "Amplifier", 0);
        const Nbt *sp = nbt_get(c, "ShowParticles");
        if (!list) {
            if (!r.tag) r.tag = nbt_new(TAG_COMPOUND, "tag");
            list = nbt_add(r.tag, nbt_new(TAG_LIST, "CustomPotionEffects"));
            list->list_type = TAG_COMPOUND;
        }
        Nbt *o = nbt_add(list, nbt_new(TAG_COMPOUND, NULL));
        nbt_set_int(o, TAG_BYTE, "Id", (int8_t)id);
        nbt_set_int(o, TAG_BYTE, "Amplifier", (int8_t)(amp < 0 ? 0 : amp));
        nbt_set_int(o, TAG_INT, "Duration", (int32_t)nbt_int(c, "Duration", 0));
        nbt_set_int(o, TAG_BYTE, "Ambient", (int8_t)nbt_int(c, "Ambient", 0) != 0);
        nbt_set_int(o, TAG_BYTE, "ShowParticles", sp && sp->type == TAG_BYTE ? sp->v.i != 0 : 1);
    }
    *out = r;
    return 1;
}

/* RecipesBanners.RecipeDuplicatePattern */
static int sp_banner_duplicate(const ItemStack *grid, int n, ItemStack *out) {
    int src = -1, blank = -1;
    for (int i = 0; i < n; i++) {
        const ItemStack *s = &grid[i];
        if (stack_empty(s)) continue;
        if (s->id != IT_BANNER) return 0;
        if (src >= 0 && blank >= 0) return 0;
        int base = s->damage & 15, patterned = banner_patterns(s) > 0;
        if (src >= 0) {
            if (patterned || base != (grid[src].damage & 15)) return 0;
            blank = i;
        } else if (blank >= 0) {
            if (!patterned || base != (grid[blank].damage & 15)) return 0;
            src = i;
        } else if (patterned) {
            src = i;
        } else {
            blank = i;
        }
    }
    if (src < 0 || blank < 0) return 0;
    if (out) {
        *out = stack_make(0, 0, 0);
        for (int i = 0; i < n; i++) {
            if (stack_empty(&grid[i]) || banner_patterns(&grid[i]) <= 0) continue;
            *out = stack_copy(&grid[i]);
            out->count = 1;
            break;
        }
    }
    return 1;
}

/* BannerPattern values() with a crafting shape or pattern item (BASE has neither) */
typedef struct { const char *hash; const char *rows; short item, data; } BannerRecipe;
#define BP_SHAPE(h, r) {h, r, 0, 0}
#define BP_ITEM(h, id, d) {h, NULL, id, d}
static const BannerRecipe BANNER_PATTERNS[] = {
    BP_SHAPE("bl", "      #  "), BP_SHAPE("br", "        #"), BP_SHAPE("tl", "#        "), BP_SHAPE("tr", "  #      "), BP_SHAPE("bs", "      ###"),
    BP_SHAPE("ts", "###      "), BP_SHAPE("ls", "#  #  #  "), BP_SHAPE("rs", "  #  #  #"), BP_SHAPE("cs", " #  #  # "), BP_SHAPE("ms", "   ###   "),
    BP_SHAPE("drs", "#   #   #"), BP_SHAPE("dls", "  # # #  "), BP_SHAPE("ss", "# ## #   "), BP_SHAPE("cr", "# # # # #"), BP_SHAPE("sc", " # ### # "),
    BP_SHAPE("bt", "    # # #"), BP_SHAPE("tt", "# # #    "), BP_SHAPE("bts", "   # # # "), BP_SHAPE("tts", " # # #   "), BP_SHAPE("ld", "## #     "),
    BP_SHAPE("rd", "     # ##"), BP_SHAPE("lud", "   #  ## "), BP_SHAPE("rud", " ##  #   "), BP_SHAPE("mc", "    #    "), BP_SHAPE("mr", " # # # # "),
    BP_SHAPE("vh", "## ## ## "), BP_SHAPE("hh", "######   "), BP_SHAPE("vhr", " ## ## ##"), BP_SHAPE("hhb", "   ######"), BP_SHAPE("bo", "#### ####"),
    BP_ITEM("cbo", 106, 0), BP_ITEM("cre", IT_SKULL, 4), BP_SHAPE("gra", "# # #  # "), BP_SHAPE("gru", " #  # # #"),
    BP_ITEM("bri", 45, 0), BP_ITEM("sku", IT_SKULL, 1), BP_ITEM("flo", 38, 8), BP_ITEM("moj", 322, 1),
};
#define N_BANNER_PATTERNS ((int)(sizeof BANNER_PATTERNS / sizeof BANNER_PATTERNS[0]))

/* RecipeAddPattern.matchPatterns */
static const BannerRecipe *banner_match_pattern(const ItemStack *grid, int n) {
    for (int p = 0; p < N_BANNER_PATTERNS; p++) {
        const BannerRecipe *bp = &BANNER_PATTERNS[p];
        int ok = 1;
        if (!bp->rows) {
            int have_item = 0, have_dye = 0;
            for (int i = 0; i < n && ok; i++) {
                const ItemStack *s = &grid[i];
                if (stack_empty(s) || s->id == IT_BANNER) continue;
                if (s->id == IT_DYE) { if (have_dye) { ok = 0; break; } have_dye = 1; continue; }
                if (!have_item && s->id == bp->item && s->damage == bp->data) { have_item = 1; continue; }   /* isItemEqual */
                ok = 0;
            }
            if (!have_item || !have_dye) ok = 0;
        } else if (n == 9) {
            int color = -1;
            for (int i = 0; i < 9 && ok; i++) {
                const ItemStack *s = &grid[i];
                char c = bp->rows[(i / 3) * 3 + i % 3];
                if (stack_empty(s) || s->id == IT_BANNER) { if (c != ' ') ok = 0; continue; }
                if (s->id != IT_DYE || (color != -1 && color != s->damage) || c == ' ') { ok = 0; break; }
                color = s->damage;
            }
        } else {
            ok = 0;
        }
        if (ok) return bp;
    }
    return NULL;
}

/* RecipesBanners.RecipeAddPattern */
static int sp_banner_add_pattern(const ItemStack *grid, int n, ItemStack *out) {
    int banner = -1;
    for (int i = 0; i < n; i++) {
        if (stack_empty(&grid[i]) || grid[i].id != IT_BANNER) continue;
        if (banner >= 0 || banner_patterns(&grid[i]) >= 6) return 0;
        banner = i;
    }
    if (banner < 0) return 0;
    const BannerRecipe *bp = banner_match_pattern(grid, n);
    if (!bp) return 0;
    if (!out) return 1;
    ItemStack r = stack_copy(&grid[banner]);
    r.count = 1;
    int color = 0;
    for (int i = 0; i < n; i++) if (!stack_empty(&grid[i]) && grid[i].id == IT_DYE) { color = grid[i].damage; break; }
    Nbt *bet = sub_compound_create(&r, "BlockEntityTag");
    Nbt *list = nbt_get(bet, "Patterns");
    if (!list || list->type != TAG_LIST) { list = nbt_add(bet, nbt_new(TAG_LIST, "Patterns")); list->list_type = TAG_COMPOUND; }
    Nbt *pc = nbt_new(TAG_COMPOUND, NULL);
    nbt_set_string(pc, "Pattern", bp->hash);
    nbt_set_int(pc, TAG_INT, "Color", color);
    nbt_add(list, pc);
    *out = r;
    return 1;
}

/* ShieldRecipes.Decoration */
static int sp_shield_decoration(const ItemStack *grid, int n, ItemStack *out) {
    int shield = -1, banner = -1;
    for (int i = 0; i < n; i++) {
        const ItemStack *s = &grid[i];
        if (stack_empty(s)) continue;
        if (s->id == IT_BANNER) { if (banner >= 0) return 0; banner = i; continue; }
        if (s->id == IT_SHIELD) {
            if (shield >= 0 || sub_compound(s, "BlockEntityTag")) return 0;
            shield = i;
            continue;
        }
        return 0;
    }
    if (shield < 0 || banner < 0) return 0;
    if (!out) return 1;
    ItemStack r = stack_copy(&grid[shield]);
    Nbt *bt = sub_compound(&grid[banner], "BlockEntityTag");
    Nbt *c = bt ? nbt_clone(bt) : nbt_new(TAG_COMPOUND, NULL);
    free(c->name);
    c->name = xstrdup("BlockEntityTag");
    nbt_set_int(c, TAG_INT, "Base", grid[banner].damage & 15);
    if (!r.tag) r.tag = nbt_new(TAG_COMPOUND, "tag");
    nbt_add(r.tag, c);                                                 /* ItemStack.setTagInfo */
    *out = r;
    return 1;
}

/* ShulkerBoxRecipes.ShulkerBoxColoring */
static int sp_shulker_coloring(const ItemStack *grid, int n, ItemStack *out) {
    int box = -1, dye = -1, nb = 0, nd = 0;
    for (int i = 0; i < n; i++) {
        const ItemStack *s = &grid[i];
        if (stack_empty(s)) continue;
        if (is_shulker_box(s->id)) { nb++; box = i; }
        else if (s->id == IT_DYE) { nd++; dye = i; }
        else return 0;
        if (nd > 1 || nb > 1) return 0;
    }
    if (nb != 1 || nd != 1) return 0;
    if (out) {
        /* BlockShulkerBox.getColoredItemStack(EnumDyeColor.byDyeDamage(dye)) -> box of meta 15 - dyeDamage */
        ItemStack r = stack_make(IT_SHULKER_FIRST + 15 - dye_dmg(grid[dye].damage), 1, 0);
        if (grid[box].tag) r.tag = nbt_clone(grid[box].tag);
        *out = r;
    }
    return 1;
}

#define REPAIR_RECIPE_INDEX 1000000
#define SPECIAL_RECIPE_INDEX 1000001
#define BANNER_DUP_RECIPE_INDEX 1000002
#define MOD_RECIPE_INDEX 1000003          /* a front end's recipe (CraftingModHooks.craft) */

const CraftingModHooks *g_crafting_mod_hooks;

/* CraftingManager.init registration order: armordye, bookcloning, mapcloning, mapextending, fireworks, repairitem,
 * tippedarrow, bannerduplicate, banneraddpattern, shielddecoration, shulkerboxcoloring, then the JSON recipes. */
static int special_find(const ItemStack *grid, int w, int h, ItemStack *out) {
    int n = w * h;
    if (sp_armor_dye(grid, n, out)) return SPECIAL_RECIPE_INDEX;
    if (maps_crafting_match(grid, w, h, out)) return SPECIAL_RECIPE_INDEX;   /* bookcloning, mapcloning, mapextending */
    if (sp_fireworks(grid, n, out)) return SPECIAL_RECIPE_INDEX;
    if (repair_match(grid, n, out)) return REPAIR_RECIPE_INDEX;
    if (sp_tipped_arrow(grid, w, h, out)) return SPECIAL_RECIPE_INDEX;
    if (sp_banner_duplicate(grid, n, out)) return BANNER_DUP_RECIPE_INDEX;
    if (sp_banner_add_pattern(grid, n, out)) return SPECIAL_RECIPE_INDEX;
    if (sp_shield_decoration(grid, n, out)) return SPECIAL_RECIPE_INDEX;
    if (sp_shulker_coloring(grid, n, out)) return SPECIAL_RECIPE_INDEX;
    return -1;
}

int crafting_find(const ItemStack *grid, int w, int h, ItemStack *out) {
    crafting_init();
    ItemStack tmp = stack_make(0, 0, 0);
    int sp = special_find(grid, w, h, out ? &tmp : NULL);
    if (sp >= 0) {
        if (out) *out = tmp;
        return sp;
    }
    for (int i = 0; i < g_recipe_count; i++) {
        if (!recipe_matches(&g_recipes[i], grid, w, h)) continue;
        if (out) *out = stack_copy(&g_recipes[i].result);
        return i;
    }
    if (g_crafting_mod_hooks && g_crafting_mod_hooks->craft) {
        ItemStack r = stack_make(0, 0, 0);
        if (g_crafting_mod_hooks->craft(grid, w, h, &r, NULL)) {
            if (out) *out = r;
            else stack_free(&r);
            return MOD_RECIPE_INDEX;
        }
    }
    if (out) *out = stack_make(0, 0, 0);
    return -1;
}

int item_container_item(int id) {
    switch (id) {
    case 326: case 327: case 335: return 325;   /* water/lava/milk bucket -> bucket */
    case 437: return 374;                        /* dragon's breath -> glass bottle */
    default: return 0;
    }
}

void crafting_remaining(const ItemStack *grid, int w, int h, ItemStack *remaining) {
    int n = w * h;
    int found = crafting_find(grid, w, h, NULL);
    if (found == SPECIAL_RECIPE_INDEX && maps_crafting_remaining(grid, w, h, remaining)) return;   /* book cloning */
    if (found == MOD_RECIPE_INDEX) {
        ItemStack r = stack_make(0, 0, 0);
        for (int i = 0; i < n; i++) remaining[i] = stack_make(0, 0, 0);
        if (g_crafting_mod_hooks->craft(grid, w, h, &r, remaining)) { stack_free(&r); return; }
        found = -1;
    }
    if (found < 0) {
        for (int i = 0; i < n; i++) remaining[i] = stack_empty(&grid[i]) ? stack_make(0, 0, 0) : stack_copy(&grid[i]);
        return;
    }
    for (int i = 0; i < n; i++) {
        int c = stack_empty(&grid[i]) ? 0 : item_container_item(grid[i].id);
        remaining[i] = c ? stack_make(c, 1, 0) : stack_make(0, 0, 0);
        /* RecipeDuplicatePattern keeps the patterned banner in the grid */
        if (!c && found == BANNER_DUP_RECIPE_INDEX && grid[i].tag && banner_patterns(&grid[i]) > 0) {
            remaining[i] = stack_copy(&grid[i]);
            remaining[i].count = 1;
        }
    }
}

/* ------------------------------------------------------------------ smelting */
typedef struct { short in_id, in_data, out_id, out_data; float xp; } Smelt;

static const Smelt SMELTING[] = {
    {15, WILDCARD, 265, 0, 0.7f}, {14, WILDCARD, 266, 0, 1.0f}, {56, WILDCARD, 264, 0, 1.0f}, {12, WILDCARD, 20, 0, 0.1f},
    {319, WILDCARD, 320, 0, 0.35f}, {363, WILDCARD, 364, 0, 0.35f}, {365, WILDCARD, 366, 0, 0.35f},
    {411, WILDCARD, 412, 0, 0.35f}, {423, WILDCARD, 424, 0, 0.35f}, {4, WILDCARD, 1, 0, 0.1f},
    {98, 0, 98, 2, 0.1f}, {337, WILDCARD, 336, 0, 0.3f}, {82, WILDCARD, 172, 0, 0.35f}, {81, WILDCARD, 351, 2, 0.2f},
    {17, WILDCARD, 263, 1, 0.15f}, {162, WILDCARD, 263, 1, 0.15f}, {129, WILDCARD, 388, 0, 1.0f},
    {392, WILDCARD, 393, 0, 0.35f}, {87, WILDCARD, 405, 0, 0.1f}, {19, 1, 19, 0, 0.15f}, {432, WILDCARD, 433, 0, 0.1f},
    {349, 0, 350, 0, 0.35f}, {349, 1, 350, 1, 0.35f},
    {16, WILDCARD, 263, 0, 0.1f}, {73, WILDCARD, 331, 0, 0.7f}, {21, WILDCARD, 351, 4, 0.2f}, {153, WILDCARD, 406, 0, 0.2f},
    {302, WILDCARD, 452, 0, 0.1f}, {303, WILDCARD, 452, 0, 0.1f}, {304, WILDCARD, 452, 0, 0.1f}, {305, WILDCARD, 452, 0, 0.1f},
    {257, WILDCARD, 452, 0, 0.1f}, {256, WILDCARD, 452, 0, 0.1f}, {258, WILDCARD, 452, 0, 0.1f}, {292, WILDCARD, 452, 0, 0.1f},
    {267, WILDCARD, 452, 0, 0.1f}, {306, WILDCARD, 452, 0, 0.1f}, {307, WILDCARD, 452, 0, 0.1f}, {308, WILDCARD, 452, 0, 0.1f},
    {309, WILDCARD, 452, 0, 0.1f}, {417, WILDCARD, 452, 0, 0.1f},
    {285, WILDCARD, 371, 0, 0.1f}, {284, WILDCARD, 371, 0, 0.1f}, {286, WILDCARD, 371, 0, 0.1f}, {294, WILDCARD, 371, 0, 0.1f},
    {283, WILDCARD, 371, 0, 0.1f}, {314, WILDCARD, 371, 0, 0.1f}, {315, WILDCARD, 371, 0, 0.1f}, {316, WILDCARD, 371, 0, 0.1f},
    {317, WILDCARD, 371, 0, 0.1f}, {418, WILDCARD, 371, 0, 0.1f},
    {159, 0, 235, 0, 0.1f}, {159, 1, 236, 0, 0.1f}, {159, 2, 237, 0, 0.1f}, {159, 3, 238, 0, 0.1f},
    {159, 4, 239, 0, 0.1f}, {159, 5, 240, 0, 0.1f}, {159, 6, 241, 0, 0.1f}, {159, 7, 242, 0, 0.1f},
    {159, 8, 243, 0, 0.1f}, {159, 9, 244, 0, 0.1f}, {159, 10, 245, 0, 0.1f}, {159, 11, 246, 0, 0.1f},
    {159, 12, 247, 0, 0.1f}, {159, 13, 248, 0, 0.1f}, {159, 14, 249, 0, 0.1f}, {159, 15, 250, 0, 0.1f},
};
#define NSMELT ((int)(sizeof SMELTING / sizeof SMELTING[0]))

static const Smelt *find_smelt(const ItemStack *in) {
    if (stack_empty(in)) return NULL;
    for (int i = 0; i < NSMELT; i++)
        if (SMELTING[i].in_id == in->id && (SMELTING[i].in_data == WILDCARD || SMELTING[i].in_data == in->damage)) return &SMELTING[i];
    return NULL;
}

ItemStack furnace_smelting_result(const ItemStack *in) {
    const Smelt *s = find_smelt(in);
    short id, data;
    const ModSmelt *m;
    if (s) return stack_make(s->out_id, 1, s->out_data);
    if (!stack_empty(in) && (m = find_mod_smelt(in, &id, &data)) != NULL) return stack_make(id, m->count, data);
    if (!stack_empty(in) && g_crafting_mod_hooks && g_crafting_mod_hooks->smelt) return g_crafting_mod_hooks->smelt(in);
    return stack_make(0, 0, 0);
}

float furnace_smelting_xp(const ItemStack *out) {
    if (stack_empty(out)) return 0.0f;
    for (int i = 0; i < NSMELT; i++)
        if (SMELTING[i].out_id == out->id && SMELTING[i].out_data == out->damage) return SMELTING[i].xp;
    for (int i = 0; i < g_msmelt_count; i++) {
        short id, data;
        if (resolve_item(g_msmelt[i].output, &id, &data) && id == out->id && (data == WILDCARD || data == out->damage))
            return g_msmelt[i].xp;
    }
    if (g_crafting_mod_hooks && g_crafting_mod_hooks->smelt_xp) {
        float f = g_crafting_mod_hooks->smelt_xp(out);
        if (f >= 0.0f) return f;
    }
    return 0.0f;
}

double java_math_random(void);                                                   /* entity.c */
Entity *entity_spawn_xp_orb(World *w, double x, double y, double z, int value);   /* mobs_misc.c */
int xp_orb_split(int value);                                                      /* EntityXPOrb.getXPSplit */
void stat_add_item(struct Player *p, const char *prefix, int item_id, int amount);   /* stats.c */

/* SlotFurnaceOutput.onCrafting for n items taken: ItemStack.onCrafting's stat.craftItem, then on the server the
 * smelting experience - floor(n * xp) plus one more with the probability of the fraction (Math.random) when xp < 1,
 * n when xp >= 1 - as EntityXPOrb.getXPSplit orbs at the player (posY + 0.5, posZ + 0.5) */
void furnace_output_taken(Entity *player, const ItemStack *out, int n) {
    if (!player || n <= 0 || stack_empty(out)) return;
    World *w = player->world;
    if (!w || w->is_remote) return;
    if (player->player) stat_add_item(player->player, "stat.craftItem.", out->id, n);
    float f = furnace_smelting_xp(out);
    if (f == 0.0f) {
        n = 0;
    } else if (f < 1.0f) {
        int k = floor_i((double)((float)n * f));
        if (k < (int)ceilf((float)n * f) && java_math_random() < (double)((float)n * f - (float)k)) k++;
        n = k;
    }
    while (n > 0) {
        int k = xp_orb_split(n);
        n -= k;
        entity_spawn_xp_orb(w, player->posX, player->posY + 0.5, player->posZ + 0.5, k);
    }
}

static int vanilla_burn_time(const ItemStack *s);

/* TileEntityFurnace.getItemBurnTime: a mod's item answers first (Item.getItemBurnTime, FurnaceFuelBurnTimeEvent),
 * then vanilla's table, then the mods' fuel handlers */
int furnace_burn_time(const ItemStack *s) {
    if (stack_empty(s)) return 0;
    const Item *it = item_by_id(s->id);
    int b;
    if (g_crafting_mod_hooks && g_crafting_mod_hooks->burn && it && it->mod_handle > 0 && (b = g_crafting_mod_hooks->burn(s)) >= 0) return b;
    b = vanilla_burn_time(s);
    if (b > 0 || !g_crafting_mod_hooks || !g_crafting_mod_hooks->burn || (it && it->mod_handle > 0)) return b;
    b = g_crafting_mod_hooks->burn(s);
    return b > 0 ? b : 0;
}

static int vanilla_burn_time(const ItemStack *s) {
    int id = s->id;
    if (id == 126) return 150;           /* wooden slab */
    if (id == 35) return 100;            /* wool */
    if (id == 171) return 67;            /* carpet */
    if (id == 65) return 300;            /* ladder */
    if (id == 143) return 100;           /* wooden button */
    const Block *b = block_from_item(item_by_id(id));
    if (b && b->material == &MAT_WOOD) return 300;
    if (id == 173) return 16000;         /* coal block */
    if (id == 268 || id == 269 || id == 270 || id == 271 || id == 290) return 200;  /* wooden tools / sword / hoe */
    if (id == 280) return 100;           /* stick */
    if (id == 261 || id == 346) return 300;
    if (id == 323) return 200;           /* sign */
    if (id == 263) return 1600;          /* coal */
    if (id == 327) return 20000;         /* lava bucket */
    if (id == 6 || id == 281) return 100; /* sapling, bowl */
    if (id == 369) return 2400;          /* blaze rod */
    if (id == 324 || (id >= 427 && id <= 431)) return 200;  /* wooden doors */
    if (id == 333 || (id >= 444 && id <= 448)) return 400;  /* boats */
    return 0;
}

int furnace_is_fuel(const ItemStack *s) { return furnace_burn_time(s) > 0; }

int brewing_is_ingredient(const ItemStack *s) {
    if (stack_empty(s)) return 0;
    switch (s->id) {
    case 353: case 414: case 377: case 382: case 375: case 378: case 396: case 370: case 376:
    case 331: case 348: case 372: case 289: case 437:
        return 1;
    case 349: if (s->damage == 3) return 1; break;
    default: break;
    }
    /* Forge's isValidIngredient: what the mods' mixes and BrewingRecipes take (mods_reg.c) */
    return mods_reg_brew_any() && mods_reg_brew_is_reagent(s);
}

/* ------------------------------------------------------------------ tile entity item lists */
void tile_items_load(const Nbt *tile, ItemStack *slots, int count) {
    for (int i = 0; i < count; i++) { stack_free(&slots[i]); slots[i] = stack_make(0, 0, 0); }
    const Nbt *items = tile ? nbt_get(tile, "Items") : NULL;
    if (!items || items->type != TAG_LIST) return;
    for (int i = 0; i < items->count; i++) {
        const Nbt *c = items->children[i];
        int slot = (int)(nbt_int(c, "Slot", -1) & 255);
        if (slot < 0 || slot >= count) continue;
        stack_free(&slots[slot]);
        slots[slot] = stack_from_nbt(c);
        if (stack_empty(&slots[slot])) stack_free(&slots[slot]);
    }
}

void tile_items_save(World *w, Nbt *tile, const ItemStack *slots, int count) {
    if (!tile) return;
    Nbt *list = nbt_new(TAG_LIST, "Items");
    list->list_type = TAG_COMPOUND;
    for (int i = 0; i < count; i++) {
        if (stack_empty(&slots[i])) continue;
        Nbt *c = stack_to_nbt(&slots[i], NULL);
        /* vanilla writes Slot first */
        Nbt *slot = nbt_new(TAG_BYTE, "Slot");
        slot->v.i = (int8_t)i;
        c->children = xrealloc(c->children, sizeof(Nbt *) * (size_t)(c->count + 1));
        memmove(c->children + 1, c->children, sizeof(Nbt *) * (size_t)c->count);
        c->children[0] = slot;
        c->count++;
        nbt_add(list, c);
    }
    nbt_add(tile, list);
    if (w) {
        int x = (int)nbt_int(tile, "x", 0), z = (int)nbt_int(tile, "z", 0);
        Chunk *ch = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
        if (ch) ch->is_modified = 1;
    }
}

/* ------------------------------------------------------------------ furnace ticking */
typedef struct { World *w; int x, y, z, value, used; } BurnCache;
static BurnCache g_burn_cache[512];

static BurnCache *burn_cache(World *w, int x, int y, int z, int create) {
    unsigned h = ((unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)z * 83492791u) % 512u;
    for (unsigned i = 0; i < 512u; i++) {
        BurnCache *c = &g_burn_cache[(h + i) % 512u];
        if (c->used && c->w == w && c->x == x && c->y == y && c->z == z) return c;
        if (!c->used) {
            if (!create) return NULL;
            c->used = 1; c->w = w; c->x = x; c->y = y; c->z = z; c->value = 0;
            return c;
        }
    }
    if (!create) return NULL;
    BurnCache *c = &g_burn_cache[h];
    c->w = w; c->x = x; c->y = y; c->z = z; c->value = 0;
    return c;
}

int tile_furnace_current_item_burn_time(World *w, int x, int y, int z) {
    BurnCache *c = burn_cache(w, x, y, z, 0);
    if (c && c->value > 0) return c->value;
    Nbt *t = tile_get(w, x, y, z);
    ItemStack items[3] = {{0}};
    tile_items_load(t, items, 3);
    int v = furnace_burn_time(&items[1]);
    for (int i = 0; i < 3; i++) stack_free(&items[i]);
    return v;
}

static int furnace_can_smelt(const ItemStack *items) {
    if (stack_empty(&items[0])) return 0;
    ItemStack r = furnace_smelting_result(&items[0]);
    if (stack_empty(&r)) return 0;
    const ItemStack *out = &items[2];
    if (stack_empty(out)) return 1;
    if (out->id != r.id || out->damage != r.damage) return 0;
    if (out->count < 64 && out->count < stack_max_size(out)) return 1;
    return out->count < stack_max_size(&r);
}

static void furnace_smelt(ItemStack *items) {
    if (!furnace_can_smelt(items)) return;
    ItemStack r = furnace_smelting_result(&items[0]);
    if (stack_empty(&items[2])) { stack_free(&items[2]); items[2] = r; }
    else { if (items[2].id == r.id) items[2].count += r.count; stack_free(&r); }   /* ItemStack.grow(result.getCount()) */
    if (items[0].id == 19 && items[0].damage == 1 && !stack_empty(&items[1]) && items[1].id == 325) {
        stack_free(&items[1]);
        items[1] = stack_make(326, 1, 0);
    }
    if (--items[0].count <= 0) stack_free(&items[0]);
}

void tile_furnace_update(World *w, int x, int y, int z) {
    Nbt *t = tile_get(w, x, y, z);
    if (!t) return;
    int bid = BS_ID(world_get_state(w, x, y, z));
    if (bid != ID_FURNACE && bid != ID_LIT_FURNACE) return;
    ItemStack items[3] = {{0}};
    tile_items_load(t, items, 3);
    int burn = (int)(int16_t)nbt_int(t, "BurnTime", 0);
    int cook = (int)(int16_t)nbt_int(t, "CookTime", 0);
    int total = (int)(int16_t)nbt_int(t, "CookTimeTotal", 0);
    int old_burn = burn, old_cook = cook, old_total = total;
    int was_burning = burn > 0, dirty = 0;
    BurnCache *bc = burn_cache(w, x, y, z, 1);
    if (burn > 0) burn--;
    if (burn > 0 || (!stack_empty(&items[1]) && !stack_empty(&items[0]))) {
        if (burn <= 0 && furnace_can_smelt(items)) {
            burn = furnace_burn_time(&items[1]);
            bc->value = burn;
            if (burn > 0) {
                dirty = 1;
                if (!stack_empty(&items[1])) {
                    int id = items[1].id;
                    if (--items[1].count <= 0) {
                        stack_free(&items[1]);
                        int c = item_container_item(id);
                        if (c) items[1] = stack_make(c, 1, 0);
                    }
                }
            }
        }
        if (burn > 0 && furnace_can_smelt(items)) {
            cook++;
            if (cook == total) {
                cook = 0;
                total = 200;
                furnace_smelt(items);
                dirty = 1;
            }
        } else {
            cook = 0;
        }
    } else if (burn <= 0 && cook > 0) {
        cook = clampi(cook - 2, 0, total);
    }
    if (was_burning != (burn > 0)) {
        dirty = 1;
        Nbt *saved = nbt_clone(t);
        furnace_set_lit(w, x, y, z, burn > 0);
        /* [blocks] BlockFurnace.setState: the TileEntity taken before the block change is validated and put back
         * with World.setTileEntity, so it keeps all its data (custom name, recipes used) and its place in
         * World.tickableTileEntities */
        int nb = BS_ID(world_get_state(w, x, y, z));
        if (nb == ID_FURNACE || nb == ID_LIT_FURNACE) {
            tile_put_back(w, x, y, z, saved);
            t = saved;
        } else {
            nbt_free(saved);
            t = tile_get(w, x, y, z);
        }
    }
    if (t) {
        if (dirty) tile_items_save(w, t, items, 3);
        if (dirty || burn != old_burn || cook != old_cook || total != old_total) {
            nbt_set_int(t, TAG_SHORT, "BurnTime", (int16_t)burn);
            nbt_set_int(t, TAG_SHORT, "CookTime", (int16_t)cook);
            nbt_set_int(t, TAG_SHORT, "CookTimeTotal", (int16_t)total);
            Chunk *ch = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
            if (ch) ch->is_modified = 1;
        }
    }
    for (int i = 0; i < 3; i++) stack_free(&items[i]);
}

/* ------------------------------------------------------------------ recipe book query API (gui_recipebook.c)
 * --- recipe book agent: read-only access to the parsed recipe list (CraftingManager.REGISTRY iteration) --- */
int crafting_recipe_count(void) { crafting_init(); return g_recipe_count; }

/* CraftingManager.getRecipe(new ResourceLocation(name)) != null ("minecraft:stick", "armordye", ...) */
int crafting_recipe_exists(const char *name) {
    static const char *const SPECIAL[] = {"armordye", "bookcloning", "mapcloning", "mapextending", "fireworks", "repairitem",
                                          "tippedarrow", "bannerduplicate", "banneraddpattern", "shielddecoration",
                                          "shulkerboxcoloring"};
    if (!name) return 0;
    const char *colon = strchr(name, ':');
    if (colon) {
        if (colon - name != 9 || strncmp(name, "minecraft", 9)) return 0;
        name = colon + 1;
    }
    for (size_t i = 0; i < sizeof SPECIAL / sizeof SPECIAL[0]; i++) if (!strcmp(SPECIAL[i], name)) return 1;
    crafting_init();
    char path[160];
    snprintf(path, sizeof path, "recipes/%s.json", name);
    for (int i = 0; i < g_recipe_count; i++) if (g_recipes[i].name && !strcmp(g_recipes[i].name, path)) return 1;
    return 0;
}

const char *crafting_recipe_name(int index) {
    crafting_init();
    if (index < 0 || index >= g_recipe_count) return "";
    return g_recipes[index].name ? g_recipes[index].name : "";
}

/* CraftingManager.REGISTRY.getNameForObject of a crafting_find index: "minecraft:stick" for recipes/stick.json, a
 * mod's "<mod>:<name>" as stored; 0 for the dynamic recipes (IRecipe.isDynamic) and a front end's own */
int crafting_recipe_registry_name(int index, char *out, size_t n) {
    const char *p = crafting_recipe_name(index);
    if (!p[0]) return 0;
    size_t l = strlen(p);
    if (!strncmp(p, "recipes/", 8) && l > 13 && !strcmp(p + l - 5, ".json")) snprintf(out, n, "minecraft:%.*s", (int)(l - 13), p + 8);
    else snprintf(out, n, "%s", p);
    return 1;
}

int adv_player_recipe_unlocked(struct Player *p, const char *recipe);   /* advancements.c: RecipeBook.isUnlocked */

/* Container.slotChangedCraftingGrid on the server: with the doLimitedCrafting rule a recipe that is not dynamic gives
 * no result unless the player's recipe book has it */
int crafting_result_allowed(const ItemStack *grid, int w, int h, World *world, struct Player *p) {
    if (!world || !p || !gamerule_int(world, "doLimitedCrafting", 0)) return 1;
    char nm[200];
    int idx = crafting_find(grid, w, h, NULL);
    if (idx < 0 || !crafting_recipe_registry_name(idx, nm, sizeof nm)) return 1;
    return adv_player_recipe_unlocked(p, nm);
}

int crafting_recipe_result(int index, ItemStack *out) {
    crafting_init();
    if (index < 0 || index >= g_recipe_count) { if (out) *out = stack_make(0, 0, 0); return 0; }
    if (out) *out = stack_copy(&g_recipes[index].result);
    return 1;
}

int crafting_recipe_shape(int index, int *w, int *h) {
    crafting_init();
    if (index < 0 || index >= g_recipe_count) return 0;
    const Recipe *r = &g_recipes[index];
    if (w) *w = r->shaped ? r->w : r->n;
    if (h) *h = r->shaped ? r->h : 1;
    return r->shaped;
}

int crafting_recipe_ingredient_count(int index) {
    crafting_init();
    if (index < 0 || index >= g_recipe_count) return 0;
    return g_recipes[index].n;
}

/* gui sweep: the option takes any metadata (RecipeItemHelper packs every sub-item of it, as Forge's
 * Ingredient.getValidItemStacksPacked does) */
int crafting_recipe_ingredient_wildcard(int index, int slot, int option) {
    crafting_init();
    if (index < 0 || index >= g_recipe_count) return 0;
    const Recipe *r = &g_recipes[index];
    if (slot < 0 || slot >= r->n || option < 0 || option >= r->ing[slot].count) return 0;
    return r->ing[slot].opts[option].data == WILDCARD;
}

/* the option'th accepted stack of ingredient slot `slot` (Ingredient.getMatchingStacks) */
int crafting_recipe_ingredient(int index, int slot, int option, ItemStack *out) {
    crafting_init();
    if (out) *out = stack_make(0, 0, 0);
    if (index < 0 || index >= g_recipe_count) return 0;
    const Recipe *r = &g_recipes[index];
    if (slot < 0 || slot >= r->n) return 0;
    const Ingredient *in = &r->ing[slot];
    if (in->count == 0) return 0;
    if (option < 0 || option >= in->count) return in->count;
    if (out) *out = stack_make(in->opts[option].id, 1, in->opts[option].data == WILDCARD ? 0 : in->opts[option].data);
    return in->count;
}
