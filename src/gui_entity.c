/* gui_entity.c - entity-backed container screens opened through g_client_hooks.open_container (x = entity id):
 *   GUI_ENTITY_MERCHANT         GuiMerchant + ContainerMerchant + InventoryMerchant + SlotMerchantResult
 *   GUI_ENTITY_HORSE            GuiScreenHorseInventory + ContainerHorseInventory (horse / donkey / mule / undead horses / llama)
 *   GUI_ENTITY_MINECART_CHEST   GuiChest backed by EntityMinecartChest (27 slots)
 *   GUI_ENTITY_MINECART_HOPPER  GuiHopper backed by EntityMinecartHopper (5 slots)
 * Slots point straight into the entity's storage; every draw / click / tick re-validates the entity so a removed
 * entity never leaves dangling slot pointers (the slots are redirected to an empty dummy array and the screen closes). */
#include "gui_container.h"
#include "render_mobs.h"
#include "textures.h"
#include "entity.h"
#include "world.h"
#include "advancements.h"   /* advancements + statistics hooks */
#include "entity_internal.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* mobs_misc.c / mobs_passive2.c accessors */
Entity *villager_customer(Entity *e);
void render_mobs_init(void);
int  nbt_equal(const Nbt *a, const Nbt *b);

enum { HF_SADDLE = 1, HF_ARMOR = 2, HF_LLAMA = 4 };
#define ID_SADDLE 329
#define ID_CARPET_ITEM 171
#define N_DUMMY 32

typedef struct {
    int entity_id;
    Entity *entity;           /* pointer as opened; compared against world_entity_by_id every access */
    int gone;
    char name[128];
    ItemStack dummy[N_DUMMY]; /* stand-in storage once the entity has disappeared */
    /* merchant */
    ItemStack trade[3];       /* InventoryMerchant slots: buy 1, buy 2, result */
    int current_recipe;       /* InventoryMerchant.currentRecipe as an index into the villager recipes, -1 none */
    int recipe_index;         /* InventoryMerchant.currentRecipeIndex */
    int selected;             /* GuiMerchant.selectedMerchantRecipe */
    Button next, prev;
    int resetting;
    /* horse */
    int horse_size, horse_columns, horse_flags;
    ItemStack old_armor;      /* slot 1 contents before the last change (armor sound) */
} EntExt;

static EntExt *ext(ContainerScreen *cs) { return cs->ext; }

/* ================================================================== entity tracking */
static Entity *ent_get(ContainerScreen *cs, Game *g) {
    EntExt *x = ext(cs);
    if (x->gone) return NULL;
    Entity *e = g->world ? world_entity_by_id(g->world, x->entity_id) : NULL;
    if (e != x->entity || !e || e->id != x->entity_id) {
        /* entity freed or replaced: never touch its storage again */
        x->gone = 1;
        if (cs->kind == GUI_ENTITY_MERCHANT) return NULL;   /* merchant slots are screen-owned */
        int k = 0;
        for (int i = 0; i < cs->c.count; i++)
            if (cs->c.slots[i].inv == INV_OTHER && k < N_DUMMY) cs->c.slots[i].st = &x->dummy[k++];
        return NULL;
    }
    return e;
}

static double dist_sq_player(Game *g, Entity *e) {
    Entity *p = &g->player->e;
    double dx = e->posX - p->posX, dy = e->posY - p->posY, dz = e->posZ - p->posZ;
    return dx * dx + dy * dy + dz * dz;
}

static void close_screen(Game *g) { game_display_screen(g, NULL); }

static void ent_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    ent_get(cs, g);
    cs_default_handle_click(cs, g, slot, button, type);
}

static void entity_name(Entity *e, const char *fallback_key, char *out, size_t n) {
    if (e && e->custom_name && e->custom_name[0]) { snprintf(out, n, "%s", e->custom_name); return; }
    if (e && e->type && e->type->old_name) {
        char key[96];
        snprintf(key, sizeof key, "entity.%s.name", e->type->old_name);
        snprintf(out, n, "%s", i18n(key));
        return;
    }
    snprintf(out, n, "%s", i18n(fallback_key));
}

static ContainerScreen *ent_screen(Game *g, int kind, Entity *e) {
    ContainerScreen *cs = container_screen_alloc(kind);
    EntExt *x = xcalloc(1, sizeof *x);
    cs->ext = x;
    x->entity_id = e->id;
    x->entity = e;
    x->current_recipe = -1;
    cs->c.owner = cs;
    cs->handle_click = ent_handle_click;
    (void)g;
    return cs;
}

/* GuiInventory.drawEntityOnScreen for any living entity (mouse_x/y already relative as in the Java callers) */
void draw_entity_on_screen(Game *g, Entity *e, int x, int y, int scale, float mouse_x, float mouse_y) {
    render_mobs_init();
    if (!e || !render_lookup(entity_type_name(e))) return;
    RenderMgr saved = g_rm;
    g_rm.world = e->world;
    g_rm.view_entity = g->player ? &g->player->e : e;
    g_rm.viewer = g->player;
    g_rm.pointed = NULL;
    g_rm.in_gui = 1;
    g_rm.render_shadow = 0;
    g_rm.overlay_active = 0;
    g_rm.light[0] = g_rm.light[1] = g_rm.light[2] = 1.0f;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_COLOR_MATERIAL);
    glPushMatrix();
    glTranslatef((float)x, (float)y, 50.0f);
    glScalef((float)-scale, (float)scale, (float)scale);
    glRotatef(180.0f, 0.0f, 0.0f, 1.0f);
    float f3 = e->renderYawOffset, f4 = e->rotationYaw, f5 = e->rotationPitch, f6 = e->prevRotationYawHead, f7 = e->rotationYawHead;
    float pr = e->prevRenderYawOffset, py = e->prevRotationYaw, pp = e->prevRotationPitch;
    glRotatef(135.0f, 0.0f, 1.0f, 0.0f);
    rm_lighting(1);
    glRotatef(-135.0f, 0.0f, 1.0f, 0.0f);
    glRotatef(-((float)atan(mouse_y / 40.0f)) * 20.0f, 1.0f, 0.0f, 0.0f);
    e->renderYawOffset = (float)atan(mouse_x / 40.0f) * 20.0f;
    e->rotationYaw = (float)atan(mouse_x / 40.0f) * 40.0f;
    e->rotationPitch = -((float)atan(mouse_y / 40.0f)) * 20.0f;
    e->rotationYawHead = e->rotationYaw;
    e->prevRotationYawHead = e->rotationYaw;
    e->prevRenderYawOffset = e->renderYawOffset;
    e->prevRotationYaw = e->rotationYaw;
    e->prevRotationPitch = e->rotationPitch;
    g_rm.player_view_y = 180.0f;
    glEnable(GL_NORMALIZE);
    rm_render_entity(e, 0.0, 0.0, 0.0, 0.0f, 1.0f, 0);
    glDisable(GL_NORMALIZE);
    e->renderYawOffset = f3; e->rotationYaw = f4; e->rotationPitch = f5; e->prevRotationYawHead = f6; e->rotationYawHead = f7;
    e->prevRenderYawOffset = pr; e->prevRotationYaw = py; e->prevRotationPitch = pp;
    glPopMatrix();
    rm_lighting(0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
    g_rm = saved;
}

/* ================================================================== merchant */
/* NBTUtil.areNBTEquals(a, b, false): every tag of a is present (recursively) in b; list elements matched in any order */
static int nbt_contained(const Nbt *a, const Nbt *b) {
    if (a == b || !a) return 1;
    if (!b || a->type != b->type) return 0;
    if (a->type == TAG_COMPOUND) {
        for (int i = 0; i < a->count; i++) {
            const Nbt *ca = a->children[i];
            if (!ca->name || !nbt_contained(ca, nbt_get(b, ca->name))) return 0;
        }
        return 1;
    }
    if (a->type == TAG_LIST) {
        if (a->count == 0) return b->count == 0;
        for (int i = 0; i < a->count; i++) {
            int found = 0;
            for (int j = 0; j < b->count && !found; j++) found = nbt_contained(a->children[i], b->children[j]);
            if (!found) return 0;
        }
        return 1;
    }
    return nbt_equal(a, b);
}

/* MerchantRecipeList.areItemStacksExactlyEqual(input, recipe) */
int merchant_stacks_exactly_equal(const ItemStack *in, const ItemStack *recipe) {
    int ein = stack_empty(in), er = stack_empty(recipe);
    if (ein || er) return ein && er;
    if (in->id != recipe->id || in->damage != recipe->damage) return 0;
    return !recipe->tag || (in->tag && nbt_contained(recipe->tag, in->tag));
}

static Entity *merchant(ContainerScreen *cs) { return ent_get(cs, &g_game); }

static MerchantRecipe *recipes(ContainerScreen *cs, int *count) {
    Entity *v = merchant(cs);
    *count = 0;
    return v ? villager_get_recipes(v, count) : NULL;
}

static int recipe_disabled(const MerchantRecipe *r) { return r->uses >= r->max_uses; }

/* MerchantRecipeList.canRecipeBeUsed */
int merchant_can_recipe_be_used(MerchantRecipe *list, int count, const ItemStack *a, const ItemStack *b, int n) {
    if (n > 0 && n < count) {
        MerchantRecipe *r = &list[n];
        int second = !stack_empty(&r->buy2);
        if (merchant_stacks_exactly_equal(a, &r->buy1) && ((stack_empty(b) && !second) || (second && merchant_stacks_exactly_equal(b, &r->buy2))) &&
            a->count >= r->buy1.count && (!second || b->count >= r->buy2.count))
            return n;
        return -1;
    }
    for (int i = 0; i < count; i++) {
        MerchantRecipe *r = &list[i];
        int second = !stack_empty(&r->buy2);
        if (!merchant_stacks_exactly_equal(a, &r->buy1) || a->count < r->buy1.count) continue;
        if ((second || !stack_empty(b)) && (!second || !merchant_stacks_exactly_equal(b, &r->buy2) || b->count < r->buy2.count)) continue;
        return i;
    }
    return -1;
}

static void set_result(EntExt *x, ItemStack st) {
    stack_free(&x->trade[2]);
    x->trade[2] = st;
}

/* InventoryMerchant.resetRecipeAndSlots */
static void merchant_reset(ContainerScreen *cs) {
    EntExt *x = ext(cs);
    if (x->resetting || x->gone) return;
    x->resetting = 1;
    x->current_recipe = -1;
    const ItemStack *a = &x->trade[0], *b = &x->trade[1];
    ItemStack empty = stack_make(0, 0, 0);
    if (stack_empty(a)) { a = b; b = &empty; }
    if (stack_empty(a)) {
        set_result(x, stack_make(0, 0, 0));
    } else {
        int count;
        MerchantRecipe *list = recipes(cs, &count);
        if (list) {
            int r = merchant_can_recipe_be_used(list, count, a, b, x->recipe_index);
            if (r >= 0 && !recipe_disabled(&list[r])) {
                x->current_recipe = r;
                set_result(x, stack_copy(&list[r].sell));
            } else if (!stack_empty(b)) {
                r = merchant_can_recipe_be_used(list, count, b, a, x->recipe_index);
                if (r >= 0 && !recipe_disabled(&list[r])) {
                    x->current_recipe = r;
                    set_result(x, stack_copy(&list[r].sell));
                } else {
                    set_result(x, stack_make(0, 0, 0));
                }
            } else {
                set_result(x, stack_make(0, 0, 0));
            }
        }
        if (merchant(cs)) villager_verify_selling_item(merchant(cs), &x->trade[2]);
    }
    x->resetting = 0;
}

static void merchant_changed(Container *c, int i) {
    if (c->slots[i].inv == INV_OTHER) merchant_reset((ContainerScreen *)c->owner);
}

/* SlotMerchantResult.doTrade */
int merchant_recipe_do_trade(const MerchantRecipe *r, ItemStack *a, ItemStack *b) {
    if (stack_empty(a) || a->id != r->buy1.id || a->count < r->buy1.count) return 0;
    if (!stack_empty(&r->buy2) && !stack_empty(b) && r->buy2.id == b->id && b->count >= r->buy2.count) {
        a->count -= r->buy1.count;
        b->count -= r->buy2.count;
        st_normalize(a);
        st_normalize(b);
        return 1;
    }
    if (stack_empty(&r->buy2) && stack_empty(b)) {
        a->count -= r->buy1.count;
        st_normalize(a);
        return 1;
    }
    return 0;
}

/* SlotMerchantResult.onTake */
static void merchant_on_take(Container *c, int i, ItemStack *taken) {
    (void)taken;
    ContainerScreen *cs = c->owner;
    EntExt *x = ext(cs);
    if (c->slots[i].inv != INV_OTHER || c->slots[i].index != 2 || x->gone) return;
    int count;
    MerchantRecipe *list = recipes(cs, &count);
    int r = x->current_recipe;
    if (!list || r < 0 || r >= count) return;
    MerchantRecipe rec = list[r];   /* the list may grow (new career tier) inside villager_use_recipe */
    if (merchant_recipe_do_trade(&rec, &x->trade[0], &x->trade[1]) || merchant_recipe_do_trade(&rec, &x->trade[1], &x->trade[0])) {
        adv_on_trade(merchant(cs), g_game.player ? &g_game.player->e : NULL, taken);   /* advancements + stats: villager_trade */
        villager_use_recipe(merchant(cs), r);
        merchant_reset(cs);
    }
}

/* ContainerMerchant.transferStackInSlot */
static ItemStack transfer_merchant(Container *c, int n) {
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
    EntExt *x = ext(cs);
    int en = x->next.enabled, ep = x->prev.enabled;
    button_init(&x->next, 1, cs->left + 120 + 27, cs->top + 24 - 1, 12, 19, "");
    button_init(&x->prev, 2, cs->left + 36 - 19, cs->top + 24 - 1, 12, 19, "");
    x->next.enabled = en;
    x->prev.enabled = ep;
    screen_button_ref(&x->next);   /* [forgegui2] "this.addButton(new MerchantButton(...))": the buttonList */
    screen_button_ref(&x->prev);
}

static void merchant_button_draw(Button *b, int forward, int mx, int my) {
    if (!b->visible || b->removed) return;
    tex_bind("textures/gui/container/villager.png");
    glColor4f(1, 1, 1, 1);
    int hovered = mx >= b->x && my >= b->y && mx < b->x + b->w && my < b->y + b->h;
    int u = 176, v = forward ? 0 : b->h;
    if (!b->enabled) u += b->w * 2;
    else if (hovered) u += b->w;
    gui_draw_tex(b->x, b->y, u, v, b->w, b->h);
}

static void merchant_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)g; (void)partial;
    EntExt *x = ext(cs);
    tex_bind("textures/gui/container/villager.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    int count;
    MerchantRecipe *list = recipes(cs, &count);
    if (list && count > 0 && x->selected >= 0 && x->selected < count && recipe_disabled(&list[x->selected])) {
        tex_bind("textures/gui/container/villager.png");
        glColor4f(1, 1, 1, 1);
        gui_draw_tex(cs->left + 83, cs->top + 21, 212, 0, 28, 21);
        gui_draw_tex(cs->left + 83, cs->top + 51, 212, 0, 28, 21);
    }
    /* GuiScreen.drawScreen: buttons */
    merchant_button_draw(&x->next, 1, mx, my);
    merchant_button_draw(&x->prev, 0, mx, my);
}

static void merchant_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    const char *name = ext(cs)->name;
    cs_draw_label(name, cs->xsize / 2 - font_width(name) / 2, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static void merchant_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    EntExt *x = ext(cs);
    gui_draw_default_background(g);
    cs_draw_container(cs, g, mx, my, partial);
    int count;
    MerchantRecipe *list = recipes(cs, &count);
    int hover_done = 0;
    if (list && count > 0 && x->selected >= 0 && x->selected < count) {
        MerchantRecipe *r = &list[x->selected];
        gui_draw_item_with_text(&r->buy1, cs->left + 36, cs->top + 24, NULL);
        if (!stack_empty(&r->buy2)) gui_draw_item_with_text(&r->buy2, cs->left + 62, cs->top + 24, NULL);
        gui_draw_item_with_text(&r->sell, cs->left + 120, cs->top + 24, NULL);
        glDisable(GL_DEPTH_TEST);
        glColor4f(1, 1, 1, 1);
        if (cs_point_in_region(cs, 36, 24, 16, 16, mx, my) && !stack_empty(&r->buy1)) {
            gui_draw_item_tooltip(g, &r->buy1, mx, my); hover_done = 1;
        } else if (!stack_empty(&r->buy2) && cs_point_in_region(cs, 62, 24, 16, 16, mx, my)) {
            gui_draw_item_tooltip(g, &r->buy2, mx, my); hover_done = 1;
        } else if (!stack_empty(&r->sell) && cs_point_in_region(cs, 120, 24, 16, 16, mx, my)) {
            gui_draw_item_tooltip(g, &r->sell, mx, my); hover_done = 1;
        } else if (recipe_disabled(r) && (cs_point_in_region(cs, 83, 21, 28, 21, mx, my) || cs_point_in_region(cs, 83, 51, 28, 21, mx, my))) {
            const char *line = i18n("merchant.deprecated");
            gui_draw_tooltip(g, &line, 1, mx, my); hover_done = 1;
        }
    }
    (void)hover_done;
    cs_render_hovered_tooltip(cs, g, mx, my);
}

static void merchant_select(ContainerScreen *cs, int idx) {
    EntExt *x = ext(cs);
    x->selected = idx;
    x->recipe_index = idx;   /* ContainerMerchant.setCurrentRecipeIndex (MC|TrSel) */
    merchant_reset(cs);
}

/* GuiMerchant.actionPerformed: it compares the button it gets with its own two ("button == this.nextButton"), so a
 * mod's does nothing here (one whose Pre setButton picked one of these acts) */
static void merchant_action(Screen *s, Game *g, Button *act) {
    ContainerScreen *cs = s->data;
    EntExt *x = ext(cs);
    int count;
    recipes(cs, &count);
    if (act == &x->next) {
        int n = x->selected + 1;
        if (n >= count) n = count - 1;
        if (n < 0) n = 0;
        merchant_select(cs, n);
    } else if (act == &x->prev) {
        merchant_select(cs, x->selected - 1 < 0 ? 0 : x->selected - 1);
    }
}

static void merchant_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    EntExt *x = ext(cs);
    /* [forgegui2] ActionPerformedEvent.Pre (cancelled: nothing, the loop ends) for its next and previous buttons, in
     * buttonList's order, then [forgegui3] the mods' (game.c screen_buttons_click: [forgegui4] each the press is on) */
    Button *own[2] = {&x->next, &x->prev};
    if (button == 0 && screen_buttons_click(own, 2, mx, my, merchant_action) == 2) return;
    cs_mouse_down(s, g, mx, my, button);
}

static int merchant_tick(ContainerScreen *cs, Game *g) {
    EntExt *x = ext(cs);
    Entity *v = ent_get(cs, g);
    /* ContainerMerchant.canInteractWith: merchant.getCustomer() == player */
    if (!v || !entity_is_alive(v) || villager_customer(v) != &g->player->e) { close_screen(g); return 1; }
    int count;
    villager_get_recipes(v, &count);
    /* GuiMerchant.updateScreen */
    x->next.enabled = x->selected < count - 1;
    x->prev.enabled = x->selected > 0;
    return 0;
}

static void merchant_close(ContainerScreen *cs, Game *g) {
    EntExt *x = ext(cs);
    Entity *v = ent_get(cs, g);
    if (v) villager_set_customer(v, NULL);
    /* ContainerMerchant.onContainerClosed: drop both payment stacks; the result is virtual */
    for (int i = 0; i < 2; i++) {
        if (stack_empty(&x->trade[i])) { stack_free(&x->trade[i]); continue; }
        ItemStack t = x->trade[i];
        memset(&x->trade[i], 0, sizeof t);
        player_toss_stack(g->player, t, 0);
    }
    stack_free(&x->trade[2]);
}

static void cs_wheel_noop(Screen *s, Game *g, int delta) { (void)s; (void)g; (void)delta; }

static const ScreenClass MERCHANT_SCREEN_CLASS = {
    "GuiMerchant", cs_init, merchant_draw, cs_tick, cs_key, merchant_mouse_down, cs_mouse_up, cs_mouse_drag, cs_wheel_noop, cs_close, 0, cs_closed};

static Screen *open_merchant(Game *g, Entity *v) {
    int count;
    if (!villager_get_recipes(v, &count)) return NULL;
    ContainerScreen *cs = ent_screen(g, GUI_ENTITY_MERCHANT, v);
    EntExt *x = ext(cs);
    /* EntityVillager.getDisplayName */
    if (v->custom_name && v->custom_name[0]) {
        snprintf(x->name, sizeof x->name, "%s", v->custom_name);
    } else {
        int prof = entity_get_int(v, "villager.profession", 0), career = entity_get_int(v, "villager.career", 0);
        const char *c = villager_career_name(prof, career);   /* vanilla's careers, or a Forge mod profession's */
        char key[64];
        if (c) snprintf(key, sizeof key, "entity.Villager.%s", c);
        else snprintf(key, sizeof key, "entity.Villager.name");
        snprintf(x->name, sizeof x->name, "%s", i18n(key));
    }
    Container *c = &cs->c;
    container_add(c, &x->trade[0], INV_OTHER, 0, 36, 53, SK_NORMAL);
    container_add(c, &x->trade[1], INV_OTHER, 1, 62, 53, SK_NORMAL);
    container_add(c, &x->trade[2], INV_OTHER, 2, 120, 53, SK_CRAFT_RESULT);   /* not valid; decrStackSize takes all */
    container_add_player_inventory(c, g->player, 8, 84);
    c->transfer = transfer_merchant;
    c->changed = merchant_changed;
    c->on_take = merchant_on_take;
    cs->texture = "textures/gui/container/villager.png";
    cs->draw_bg = merchant_bg;
    cs->draw_fg = merchant_fg;
    cs->on_tick = merchant_tick;
    cs->on_close = merchant_close;
    cs->layout = merchant_layout;
    return screen_new(&MERCHANT_SCREEN_CLASS, cs);
}

/* ================================================================== horse inventory */
static int horse_is_armor(EntExt *x, const ItemStack *st) {
    if (stack_empty(st) || !(x->horse_flags & HF_ARMOR)) return 0;
    if (x->horse_flags & HF_LLAMA) return st->id == ID_CARPET_ITEM;
    return st->id >= 417 && st->id <= 419;
}

static int horse_slot_valid(Container *c, int i, const ItemStack *st) {
    ContainerScreen *cs = c->owner;
    EntExt *x = ext(cs);
    if (c->slots[i].inv != INV_OTHER) return 1;
    if (c->slots[i].index == 0) return !stack_empty(st) && st->id == ID_SADDLE && stack_empty(c->slots[i].st) && (x->horse_flags & HF_SADDLE);
    if (c->slots[i].index == 1) return horse_is_armor(x, st);
    return 1;
}

static int horse_slot_limit(Container *c, int i) { return c->slots[i].inv == INV_OTHER && c->slots[i].index == 1 ? 1 : 64; }

static void horse_changed(Container *c, int i) {
    ContainerScreen *cs = c->owner;
    EntExt *x = ext(cs);
    if (c->slots[i].inv != INV_OTHER) return;
    Entity *e = ent_get(cs, c->g);
    if (!e) return;
    horse_inventory_changed(e, &x->old_armor);
    stack_free(&x->old_armor);
    x->old_armor = stack_copy(c->slots[1].st);
}

/* ContainerHorseInventory.transferStackInSlot */
static ItemStack transfer_horse(Container *c, int n) {
    ContainerScreen *cs = c->owner;
    EntExt *x = ext(cs);
    int size = x->horse_size;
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
    if (c->changed) c->changed(c, n);
    return ret;
}

static void horse_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)partial;
    EntExt *x = ext(cs);
    tex_bind("textures/gui/container/horse.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    if (x->horse_columns > 0) gui_draw_tex(cs->left + 79, cs->top + 17, 0, cs->ysize, x->horse_columns * 18, 54);
    if (x->horse_flags & HF_SADDLE) gui_draw_tex(cs->left + 7, cs->top + 35 - 18, 18, cs->ysize + 54, 18, 18);
    if (x->horse_flags & HF_ARMOR) gui_draw_tex(cs->left + 7, cs->top + 35, (x->horse_flags & HF_LLAMA) ? 36 : 0, cs->ysize + 54, 18, 18);
    Entity *e = ent_get(cs, g);
    if (e) draw_entity_on_screen(g, e, cs->left + 51, cs->top + 60, 17, (float)(cs->left + 51) - (float)mx, (float)(cs->top + 75 - 50) - (float)my);
}

static void horse_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    cs_draw_label(ext(cs)->name, 8, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static int horse_tick(ContainerScreen *cs, Game *g) {
    Entity *e = ent_get(cs, g);
    /* ContainerHorseInventory.canInteractWith: alive and getDistance < 8 */
    if (!e || !entity_is_alive(e) || dist_sq_player(g, e) >= 64.0) { close_screen(g); return 1; }
    int size, cols, flags;
    horse_inventory(e, &size, &cols, &flags);
    /* the chest was removed (or the inventory resized) while open: the container no longer matches the entity */
    if (size != ext(cs)->horse_size) { close_screen(g); return 1; }
    return 0;
}

static void horse_close(ContainerScreen *cs, Game *g) { (void)g; stack_free(&ext(cs)->old_armor); }

static Screen *open_horse(Game *g, Entity *e) {
    int size, cols, flags;
    ItemStack *inv = horse_inventory(e, &size, &cols, &flags);
    if (!inv) return NULL;
    ContainerScreen *cs = ent_screen(g, GUI_ENTITY_HORSE, e);
    EntExt *x = ext(cs);
    x->horse_size = size;
    x->horse_columns = cols;
    x->horse_flags = flags;
    x->old_armor = stack_copy(&inv[1]);
    entity_name(e, "entity.Horse.name", x->name, sizeof x->name);
    Container *c = &cs->c;
    /* Slot.isEnabled == false slots stay in the container (indices matter) but are placed out of reach */
    container_add(c, &inv[0], INV_OTHER, 0, (flags & HF_SADDLE) ? 8 : -10000, 18, SK_CUSTOM);
    container_add(c, &inv[1], INV_OTHER, 1, (flags & HF_ARMOR) ? 8 : -10000, 36, SK_CUSTOM);
    for (int r = 0; r < 3 && cols > 0; r++)
        for (int i = 0; i < cols; i++) container_add(c, &inv[2 + i + r * cols], INV_OTHER, 2 + i + r * cols, 80 + i * 18, 18 + r * 18, SK_NORMAL);
    container_add_player_inventory(c, g->player, 8, 84);
    c->transfer = transfer_horse;
    c->changed = horse_changed;
    c->custom_valid = horse_slot_valid;
    c->custom_limit = horse_slot_limit;
    cs->texture = "textures/gui/container/horse.png";
    cs->draw_bg = horse_bg;
    cs->draw_fg = horse_fg;
    cs->on_tick = horse_tick;
    cs->on_close = horse_close;
    return container_screen_open(cs);
}

/* ================================================================== minecart chest / hopper */
static ItemStack transfer_cart_chest(Container *c, int n) { return transfer_tile_then_player(c, n, 27, 0); }
static ItemStack transfer_cart_hopper(Container *c, int n) { return transfer_tile_then_player(c, n, 5, 0); }

static int cart_tick(ContainerScreen *cs, Game *g) {
    Entity *e = ent_get(cs, g);
    /* EntityMinecartContainer.isUsableByPlayer */
    if (!e || e->isDead || dist_sq_player(g, e) > 64.0) { close_screen(g); return 1; }
    return 0;
}

static void cart_chest_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    ent_get(cs, g);
    int rows = (cs->ysize - 114) / 18;
    tex_bind("textures/gui/container/generic_54.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, rows * 18 + 17);
    gui_draw_tex(cs->left, cs->top + rows * 18 + 17, 0, 126, cs->xsize, 96);
}

static void cart_hopper_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    ent_get(cs, g);
    tex_bind("textures/gui/container/hopper.png");
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
}

static void cart_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)g; (void)mx; (void)my;
    cs_draw_label(ext(cs)->name, 8, 6);
    cs_draw_label(i18n("container.inventory"), 8, cs->ysize - 96 + 2);
}

static Screen *open_cart(Game *g, Entity *e, int kind) {
    int count;
    ItemStack *inv = minecart_inventory(e, &count);
    int want = kind == GUI_ENTITY_MINECART_CHEST ? 27 : 5;
    if (!inv || count != want) return NULL;
    ContainerScreen *cs = ent_screen(g, kind, e);
    EntExt *x = ext(cs);
    entity_name(e, kind == GUI_ENTITY_MINECART_CHEST ? "entity.MinecartChest.name" : "entity.MinecartHopper.name", x->name, sizeof x->name);
    Container *c = &cs->c;
    if (kind == GUI_ENTITY_MINECART_CHEST) {
        /* GuiChest / ContainerChest with 3 rows */
        cs->ysize = 114 + 3 * 18;
        for (int r = 0; r < 3; r++)
            for (int i = 0; i < 9; i++) container_add(c, &inv[i + r * 9], INV_OTHER, i + r * 9, 8 + i * 18, 18 + r * 18, SK_NORMAL);
        container_add_player_inventory(c, g->player, 8, 103 - 18);
        c->transfer = transfer_cart_chest;
        cs->texture = "textures/gui/container/generic_54.png";
        cs->draw_bg = cart_chest_bg;
    } else {
        /* GuiHopper / ContainerHopper */
        cs->ysize = 133;
        for (int i = 0; i < 5; i++) container_add(c, &inv[i], INV_OTHER, i, 44 + i * 18, 20, SK_NORMAL);
        container_add_player_inventory(c, g->player, 8, 51);
        c->transfer = transfer_cart_hopper;
        cs->texture = "textures/gui/container/hopper.png";
        cs->draw_bg = cart_hopper_bg;
    }
    cs->draw_fg = cart_fg;
    cs->on_tick = cart_tick;
    return container_screen_open(cs);
}

/* ================================================================== entry point (gui_containers.c screen_container) */
Screen *screen_entity_container(Game *g, int kind, int entity_id) {
    if (!g->player || !g->world) return NULL;
    Entity *e = world_entity_by_id(g->world, entity_id);
    if (!e) return NULL;
    switch (kind) {
    case GUI_ENTITY_MERCHANT: return open_merchant(g, e);
    case GUI_ENTITY_HORSE: return open_horse(g, e);
    case GUI_ENTITY_MINECART_CHEST: case GUI_ENTITY_MINECART_HOPPER: return open_cart(g, e, kind);
    default: return NULL;
    }
}
