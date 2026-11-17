/* gui_inventory.c - Container.slotClick framework, GuiContainer input/drawing, ContainerPlayer + GuiInventory and
 * GuiContainerCreative (all creative tabs, search, scrolling, survival inventory tab, destroy slot). */
#include "gui_container.h"
#include "mods_reg.h"   /* the Lua mods' brewing, potion types and enchantments */
#include "advancements.h"   /* statistics + recipe book hooks */
#include "net.h"
#include "textures.h"
#include "model.h"
#include "entity.h"
#include "mods.h"           /* ModCreative: the mod items and mod tabs the creative menu shows, through a hook */
#include "gui_screens.h"
#include "render_mobs.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

Nbt *nbt_clone(const Nbt *t);
int  stack_tags_equal(const ItemStack *a, const ItemStack *b);
int  stack_is_stackable(const ItemStack *s);
Entity *entity_spawn_item(World *w, double x, double y, double z, ItemStack stack);

/* ================================================================== stack helpers */
void st_normalize(ItemStack *s) {
    if (s->id == 0 || s->count <= 0) {
        stack_free(s);
        memset(s, 0, sizeof *s);
    }
}

ItemStack st_split(ItemStack *s, int n) {
    if (stack_empty(s) || n <= 0) return stack_make(0, 0, 0);
    int k = n < s->count ? n : s->count;
    ItemStack r = stack_copy(s);
    r.count = k;
    s->count -= k;
    st_normalize(s);
    return r;
}

int st_item_equal(const ItemStack *a, const ItemStack *b) {
    return !stack_empty(a) && !stack_empty(b) && a->id == b->id && a->damage == b->damage;
}

void st_set(ItemStack *dst, ItemStack src) {
    if (dst->tag != src.tag) stack_free(dst);
    *dst = src;
    st_normalize(dst);
}

static int shift_down(void) {
    return plat_key_down(KEY_LSHIFT) || plat_key_down(KEY_RSHIFT) || game_script_key_held(KEY_LSHIFT) || game_script_key_held(KEY_RSHIFT);
}
static int ctrl_down(void) { return plat_key_down(KEY_LCONTROL) || plat_key_down(KEY_RCONTROL); }

/* ================================================================== player helpers */
Entity *player_toss_stack_entity(Player *p, ItemStack st, int trace) {
    if (stack_empty(&st)) { stack_free(&st); return NULL; }
    Entity *e = &p->e;
    World *w = e->world;
    if (!w) { stack_free(&st); return NULL; }
    if (w->is_remote) {
        /* EntityPlayerSP.dropItemAndGetStack returns ItemStack.EMPTY without spawning anything: on the client a
         * drop is only the request already sent (CPacketPlayerDigging, CPacketClickWindow,
         * CPacketCreativeInventoryAction) and the item entity is the server's, which reaches the client through
         * the tracker. Spawned here as well it would be a second, client-only item that nothing can pick up.
         * dropItem(stack, false, trace) still draws its motion from the player's Random: four nextFloat calls. */
        for (int i = 0; i < 4; i++) (void)jr_next_float(&e->rand);
        stack_free(&st);
        return NULL;
    }
    Entity *it = entity_spawn_item(w, e->posX, e->posY - 0.30000001192092896 + (double)e->eyeHeight, e->posZ, st);
    if (!it) return NULL;
    it->pickupDelay = 40;
    if (trace) entity_item_set_thrower(it, entity_player_name(e));   /* [entities] EntityPlayer.dropItem traceItem */
    float f = 0.3f;
    it->motionX = (double)(-mh_sin(e->rotationYaw * 0.017453292f) * mh_cos(e->rotationPitch * 0.017453292f) * f);
    it->motionZ = (double)(mh_cos(e->rotationYaw * 0.017453292f) * mh_cos(e->rotationPitch * 0.017453292f) * f);
    it->motionY = (double)(-mh_sin(e->rotationPitch * 0.017453292f) * f + 0.1f);
    /* [entities] EntityPlayer.dropItem draws from the player's own Random (was World.rand) */
    float a = jr_next_float(&e->rand) * 6.2831855f;
    f = 0.02f * jr_next_float(&e->rand);
    it->motionX += cos((double)a) * (double)f;
    it->motionY += (double)(jr_float_diff(&e->rand) * 0.1f);
    it->motionZ += sin((double)a) * (double)f;
    /* ForgeHooks.onPlayerTossEvent: ItemTossEvent; a cancelled toss has no item (it leaves the world before its
     * first tick, and the stack is gone from the player, as under Forge) */
    if (!mods_event_item_toss(it, e)) { entity_set_dead(it); return NULL; }
    return it;
}

void player_toss_stack(Player *p, ItemStack st, int trace) { (void)player_toss_stack_entity(p, st, trace); }

void player_place_back(Player *p, ItemStack st) {
    if (stack_empty(&st)) { stack_free(&st); return; }
    player_add_item(p, &st);
    if (st.count > 0) player_toss_stack(p, st, 0);
    else stack_free(&st);
}

int equipment_slot_for(const ItemStack *st) {
    if (stack_empty(st)) return -1;
    if (st->id == 86 || st->id == 397) return 3;
    const Item *it = item_by_id(st->id);
    if (it && it->mod_handle > 0) {
        /* a mod item's own slot (Forge's getSlotForItemStack: getEquipmentSlot, an ItemArmor's type, isShield) */
        int ms = stack_mod_equip_slot(st, NULL);
        if (ms >= 0) return ms == EQ_MAINHAND ? -1 : ms == EQ_OFFHAND ? 4 : ms - EQ_FEET;
    }
    if (it && it->kind == ITEM_ARMOR) return it->armor_slot;
    if (st->id == 443) return 2;
    if (st->id == 442) return 4;
    return -1;
}

static int has_binding_curse(const ItemStack *st) {
    Nbt *ench = st->tag ? nbt_get(st->tag, "ench") : NULL;
    for (int i = 0; ench && i < ench->count; i++)
        if (nbt_int(ench->children[i], "id", -1) == 10) return 1;
    return 0;
}

/* ================================================================== slots */
static Player *cplayer(Container *c) { return c->player ? c->player : c->g ? c->g->player : NULL; }

int slot_is_valid(Container *c, int i, const ItemStack *st) {
    const CSlot *s = &c->slots[i];
    switch (s->kind) {
    case SK_ARMOR: {
        /* Forge's SlotArmor.isItemValid: Item.isValidArmor(stack, slot, player), which a mod item may answer */
        int v = stack_empty(st) ? -1 : stack_mod_valid_armor(st, EQ_FEET + s->armor_type, NULL);
        if (v >= 0) return v;
        return equipment_slot_for(st) == s->armor_type;
    }
    case SK_CRAFT_RESULT: case SK_FURNACE_OUT: case SK_OUTPUT: return 0;
    case SK_FURNACE_FUEL: return furnace_is_fuel(st) || (!stack_empty(st) && st->id == 325);
    case SK_POTION: return !stack_empty(st) && (st->id == 373 || st->id == 438 || st->id == 441 || st->id == 374 ||
                                               (mods_reg_brew_any() && mods_reg_brew_is_input(st)));   /* Forge's isValidInput */
    case SK_BREW_INGREDIENT: return brewing_is_ingredient(st);
    case SK_BREW_FUEL: return !stack_empty(st) && st->id == 377;
    case SK_SHULKER: return !(st->id >= 219 && st->id <= 234);
    case SK_BEACON_PAYMENT: return !stack_empty(st) && (st->id == 388 || st->id == 264 || st->id == 266 || st->id == 265);
    case SK_ENCHANT_LAPIS: return !stack_empty(st) && st->id == 351 && st->damage == 4;
    case SK_CUSTOM: return c->custom_valid ? c->custom_valid(c, i, st) : 1;
    default: return 1;
    }
}

static int slot_limit(Container *c, int i) {
    switch (c->slots[i].kind) {
    case SK_ARMOR: case SK_POTION: case SK_BEACON_PAYMENT: case SK_ENCHANT_ITEM: return 1;
    case SK_CUSTOM: return c->custom_limit ? c->custom_limit(c, i) : 64;
    default: return 64;
    }
}

int slot_item_limit(Container *c, int i, const ItemStack *st) {
    if (c->slots[i].kind == SK_FURNACE_FUEL && !stack_empty(st) && st->id == 325) return 1;
    return slot_limit(c, i);
}

int slot_can_take(Container *c, int i) {
    const CSlot *s = &c->slots[i];
    Player *p = cplayer(c);
    if (s->kind == SK_ARMOR && !stack_empty(s->st) && p && !p->is_creative && has_binding_curse(s->st)) return 0;
    if (s->kind == SK_LOCKED && !stack_empty(s->st)) return !(s->st->tag && nbt_get(s->st->tag, "CustomCreativeLock"));
    if (c->custom_can_take && !c->custom_can_take(c, i)) return 0;
    return 1;
}

static void slot_changed(Container *c, int i) {
    c->dirty = 1;
    if (c->changed) c->changed(c, i);
}

void slot_put(Container *c, int i, ItemStack st) {
    st_set(c->slots[i].st, st);
    slot_changed(c, i);
}

ItemStack slot_decr(Container *c, int i, int n) {
    CSlot *s = &c->slots[i];
    ItemStack r;
    if (s->kind == SK_CRAFT_RESULT) {           /* InventoryCraftResult.decrStackSize removes everything */
        r = *s->st;
        memset(s->st, 0, sizeof *s->st);
    } else {
        if (s->kind == SK_FURNACE_OUT && !stack_empty(s->st)) c->removed += n < s->st->count ? n : s->st->count;
        r = st_split(s->st, n);
    }
    slot_changed(c, i);
    return r;
}

static void slot_on_take(Container *c, int i, ItemStack *taken) {
    c->dirty = 1;
    if (c->on_take) c->on_take(c, i, taken);
}

/* ================================================================== Container */
void container_init(Container *c, Game *g) {
    memset(c, 0, sizeof *c);
    c->g = g;
    c->drag_mode = -1;
}

int container_add(Container *c, ItemStack *st, int inv, int index, int x, int y, int kind) {
    if (c->count >= MAX_SLOTS) return -1;
    CSlot *s = &c->slots[c->count];
    memset(s, 0, sizeof *s);
    s->st = st; s->inv = inv; s->index = index; s->x = x; s->y = y; s->kind = kind;
    return c->count++;
}

void container_add_player_inventory(Container *c, Player *p, int x0, int y0) {
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 9; i++) container_add(c, &p->main[i + (r + 1) * 9], INV_PLAYER, i + (r + 1) * 9, x0 + i * 18, y0 + r * 18, SK_NORMAL);
    for (int i = 0; i < 9; i++) container_add(c, &p->main[i], INV_PLAYER, i, x0 + i * 18, y0 + 58, SK_NORMAL);
}

int container_can_add_to_slot(Container *c, int slot, const ItemStack *st, int ignore_count) {
    const ItemStack *cur = slot >= 0 ? c->slots[slot].st : NULL;
    int empty = !cur || stack_empty(cur);
    if (!empty && st_item_equal(st, cur) && stack_tags_equal(cur, st))
        return cur->count + (ignore_count ? 0 : st->count) <= stack_max_size(st);
    return empty;
}

void container_compute_stack_size(int n, int mode, ItemStack *st, int existing) {
    switch (mode) {
    case 0: st->count = (int)floor((float)st->count / (float)n); break;
    case 1: st->count = 1; break;
    case 2: { const Item *it = item_by_id(st->id); st->count = it ? it->max_stack : 64; break; }
    default: break;
    }
    st->count += existing;
}

static void reset_drag(Container *c) {
    c->drag_event = 0;
    c->drag_count = 0;
}

static int drag_contains(Container *c, int slot) {
    for (int i = 0; i < c->drag_count; i++) if (c->drag_slots[i] == slot) return 1;
    return 0;
}

static int can_merge_slot(Container *c, int i) { return c->can_merge_slot ? c->can_merge_slot(c, i) : 1; }
static int can_drag_into(Container *c, int i) { return c->can_drag_into ? c->can_drag_into(c, i) : 1; }

int container_merge(Container *c, ItemStack *st, int start, int end, int reverse) {
    int merged = 0;
    int i = reverse ? end - 1 : start;
    if (stack_is_stackable(st)) {
        while (!stack_empty(st) && (reverse ? i >= start : i < end)) {
            ItemStack *s2 = c->slots[i].st;
            const Item *it = item_by_id(st->id);
            int subtypes = it && it->cls->has_subtypes(it);
            if (!stack_empty(s2) && s2->id == st->id && !(subtypes && st->damage != s2->damage) && stack_tags_equal(st, s2)) {
                int total = s2->count + st->count, max = stack_max_size(st);
                if (total <= max) {
                    st->count = 0;
                    s2->count = total;
                    slot_changed(c, i);
                    merged = 1;
                } else if (s2->count < max) {
                    st->count -= max - s2->count;
                    s2->count = max;
                    slot_changed(c, i);
                    merged = 1;
                }
            }
            i += reverse ? -1 : 1;
        }
    }
    if (!stack_empty(st)) {
        i = reverse ? end - 1 : start;
        while (reverse ? i >= start : i < end) {
            if (stack_empty(c->slots[i].st) && slot_is_valid(c, i, st)) {
                int lim = slot_limit(c, i);
                slot_put(c, i, st_split(st, st->count > lim ? lim : st->count));
                merged = 1;
                break;
            }
            i += reverse ? -1 : 1;
        }
    }
    st_normalize(st);
    return merged;
}

ItemStack container_slot_click(Container *c, int n, int n2, int type) {
    ItemStack result = stack_make(0, 0, 0);
    Player *p = cplayer(c);
    if (!p) return result;
    ItemStack *cursor = &p->cursor;
    if (type == CT_QUICK_CRAFT) {
        int prev = c->drag_event;
        c->drag_event = n2 & 3;
        if ((prev != 1 || c->drag_event != 2) && prev != c->drag_event) {
            reset_drag(c);
        } else if (stack_empty(cursor)) {
            reset_drag(c);
        } else if (c->drag_event == 0) {
            c->drag_mode = n2 >> 2 & 3;
            if (c->drag_mode == 0 || c->drag_mode == 1 || (c->drag_mode == 2 && p->is_creative)) {
                c->drag_event = 1;
                c->drag_count = 0;
            } else {
                reset_drag(c);
            }
        } else if (c->drag_event == 1) {
            if (n >= 0 && n < c->count && container_can_add_to_slot(c, n, cursor, 1) && slot_is_valid(c, n, cursor) &&
                (c->drag_mode == 2 || cursor->count > c->drag_count) && can_drag_into(c, n) && !drag_contains(c, n))
                c->drag_slots[c->drag_count++] = n;
        } else if (c->drag_event == 2) {
            if (c->drag_count > 0) {
                ItemStack copy = stack_copy(cursor);
                int remaining = cursor->count;
                for (int k = 0; k < c->drag_count; k++) {
                    int s = c->drag_slots[k];
                    if (!container_can_add_to_slot(c, s, cursor, 1) || !slot_is_valid(c, s, cursor) ||
                        (c->drag_mode != 2 && cursor->count < c->drag_count) || !can_drag_into(c, s)) continue;
                    ItemStack put = stack_copy(&copy);
                    int existing = stack_empty(c->slots[s].st) ? 0 : c->slots[s].st->count;
                    container_compute_stack_size(c->drag_count, c->drag_mode, &put, existing);
                    int lim = stack_max_size(&put), il = slot_item_limit(c, s, &put);
                    if (il < lim) lim = il;
                    if (put.count > lim) put.count = lim;
                    remaining -= put.count - existing;
                    slot_put(c, s, put);
                }
                copy.count = remaining;
                st_set(cursor, copy);
            }
            reset_drag(c);
        } else {
            reset_drag(c);
        }
    } else if (c->drag_event != 0) {
        reset_drag(c);
    } else if ((type == CT_PICKUP || type == CT_QUICK_MOVE) && (n2 == 0 || n2 == 1)) {
        if (n == -999) {
            if (!stack_empty(cursor)) {
                if (n2 == 0) {
                    ItemStack t = *cursor;
                    memset(cursor, 0, sizeof *cursor);
                    player_toss_stack(p, t, 1);
                } else {
                    player_toss_stack(p, st_split(cursor, 1), 1);
                }
            }
        } else if (type == CT_QUICK_MOVE) {
            if (n < 0 || n >= c->count || !slot_can_take(c, n)) return result;
            ItemStack t = c->transfer ? c->transfer(c, n) : stack_make(0, 0, 0);
            while (!stack_empty(&t) && st_item_equal(c->slots[n].st, &t)) {
                stack_free(&result);
                result = stack_copy(&t);
                stack_free(&t);
                t = c->transfer(c, n);
            }
            stack_free(&t);
        } else {
            if (n < 0 || n >= c->count) return result;
            ItemStack *s7 = c->slots[n].st;
            if (!stack_empty(s7)) result = stack_copy(s7);
            if (stack_empty(s7)) {
                if (!stack_empty(cursor) && slot_is_valid(c, n, cursor)) {
                    int k = n2 == 0 ? cursor->count : 1;
                    int lim = slot_item_limit(c, n, cursor);
                    if (k > lim) k = lim;
                    slot_put(c, n, st_split(cursor, k));
                }
            } else if (slot_can_take(c, n)) {
                if (stack_empty(cursor)) {
                    int k = n2 == 0 ? s7->count : (s7->count + 1) / 2;
                    st_set(cursor, slot_decr(c, n, k));
                    slot_on_take(c, n, cursor);
                } else if (slot_is_valid(c, n, cursor)) {
                    if (s7->id != cursor->id || s7->damage != cursor->damage || !stack_tags_equal(s7, cursor)) {
                        if (cursor->count <= slot_item_limit(c, n, cursor)) {
                            ItemStack t = *s7;
                            *s7 = *cursor;
                            *cursor = t;
                            slot_changed(c, n);
                        }
                    } else {
                        int k = n2 == 0 ? cursor->count : 1;
                        if (k > slot_item_limit(c, n, cursor) - s7->count) k = slot_item_limit(c, n, cursor) - s7->count;
                        if (k > stack_max_size(cursor) - s7->count) k = stack_max_size(cursor) - s7->count;
                        cursor->count -= k;
                        s7->count += k;
                        st_normalize(cursor);
                    }
                } else if (s7->id == cursor->id && stack_max_size(cursor) > 1) {
                    const Item *it = item_by_id(s7->id);
                    int subtypes = it && it->cls->has_subtypes(it);
                    int k = s7->count;
                    if (!(subtypes && s7->damage != cursor->damage) && stack_tags_equal(s7, cursor) && k + cursor->count <= stack_max_size(cursor)) {
                        cursor->count += k;
                        ItemStack taken = slot_decr(c, n, k);
                        stack_free(&taken);
                        slot_on_take(c, n, cursor);
                    }
                }
            }
            slot_changed(c, n);
        }
    } else if (type == CT_SWAP && n2 >= 0 && n2 < 9) {
        if (n < 0 || n >= c->count) return result;
        ItemStack *hot = &p->main[n2];
        ItemStack *s10 = c->slots[n].st;
        if (!stack_empty(hot) || !stack_empty(s10)) {
            if (stack_empty(hot)) {
                if (slot_can_take(c, n)) {
                    ItemStack moved = *s10;
                    ItemStack take_copy = stack_copy(&moved);
                    memset(s10, 0, sizeof *s10);
                    st_set(hot, moved);
                    slot_changed(c, n);
                    slot_on_take(c, n, &take_copy);
                    stack_free(&take_copy);
                }
            } else if (stack_empty(s10)) {
                if (slot_is_valid(c, n, hot)) {
                    int lim = slot_item_limit(c, n, hot);
                    if (hot->count > lim) {
                        slot_put(c, n, st_split(hot, lim));
                    } else {
                        ItemStack moved = *hot;
                        memset(hot, 0, sizeof *hot);
                        slot_put(c, n, moved);
                    }
                }
            } else if (slot_can_take(c, n) && slot_is_valid(c, n, hot)) {
                int lim = slot_item_limit(c, n, hot);
                if (hot->count > lim) {
                    ItemStack old = *s10;
                    memset(s10, 0, sizeof *s10);
                    slot_put(c, n, st_split(hot, lim));
                    slot_on_take(c, n, &old);
                    player_add_item(p, &old);
                    if (old.count > 0) player_toss_stack(p, old, 1);
                    else stack_free(&old);
                } else {
                    ItemStack old = *s10;
                    *s10 = *hot;
                    *hot = old;
                    slot_changed(c, n);
                    slot_on_take(c, n, hot);
                }
            }
        }
    } else if (type == CT_CLONE && p->is_creative && stack_empty(cursor) && n >= 0) {
        if (n < c->count && !stack_empty(c->slots[n].st)) {
            ItemStack t = stack_copy(c->slots[n].st);
            t.count = stack_max_size(&t);
            st_set(cursor, t);
        }
    } else if (type == CT_THROW && stack_empty(cursor) && n >= 0) {
        if (n < c->count && !stack_empty(c->slots[n].st) && slot_can_take(c, n)) {
            ItemStack t = slot_decr(c, n, n2 == 0 ? 1 : c->slots[n].st->count);
            slot_on_take(c, n, &t);
            player_toss_stack(p, t, 1);
        }
    } else if (type == CT_PICKUP_ALL && n >= 0) {
        if (!(stack_empty(cursor) || (n < c->count && !stack_empty(c->slots[n].st) && slot_can_take(c, n)))) {
            int start = n2 == 0 ? 0 : c->count - 1, step = n2 == 0 ? 1 : -1;
            for (int pass = 0; pass < 2; pass++) {
                for (int j = start; j >= 0 && j < c->count && cursor->count < stack_max_size(cursor); j += step) {
                    ItemStack *s14 = c->slots[j].st;
                    if (stack_empty(s14) || !container_can_add_to_slot(c, j, cursor, 1) || !slot_can_take(c, j) || !can_merge_slot(c, j)) continue;
                    if (pass == 0 && s14->count == stack_max_size(s14)) continue;
                    int k = stack_max_size(cursor) - cursor->count;
                    if (s14->count < k) k = s14->count;
                    ItemStack taken = slot_decr(c, j, k);
                    cursor->count += k;
                    slot_on_take(c, j, &taken);
                    stack_free(&taken);
                }
            }
        }
    }
    return result;
}

/* generic: tile slots [0, tile_slots) + player inventory after */
ItemStack transfer_tile_then_player(Container *c, int n, int tile_slots, int check_count) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int ok = n < tile_slots ? container_merge(c, s2, tile_slots, c->count, 1) : container_merge(c, s2, 0, tile_slots, 0);
    if (!ok) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s2);
    slot_changed(c, n);
    if (check_count) {
        if (s2->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
        slot_on_take(c, n, s2);
    }
    return ret;
}

/* ================================================================== crafting grids */
void craft_recompute(CraftState *cs) {
    ItemStack out;
    stack_free(&cs->result);
    crafting_find(cs->grid, cs->w, cs->h, &out);
    cs->result = out;
    st_normalize(&cs->result);
    /* Container.slotChangedCraftingGrid: the integrated server sends the result as an SPacketSetSlot */
    if (!net_active()) tutorial_handle_set_slot(&cs->result);
}

void craft_on_take(Container *c, CraftState *cs) {
    int n = cs->w * cs->h;
    ItemStack remaining[9];
    crafting_remaining(cs->grid, cs->w, cs->h, remaining);
    Player *p = cplayer(c);
    adv_on_crafted(p, cs->grid, cs->w, cs->h);   /* stats craftItem + recipe_unlocked */
    for (int i = 0; i < n; i++) {
        ItemStack *g = &cs->grid[i];
        ItemStack *r = &remaining[i];
        if (!stack_empty(g)) {
            g->count--;
            st_normalize(g);
        }
        if (stack_empty(r)) { stack_free(r); continue; }
        if (stack_empty(g)) {
            st_set(g, *r);
            continue;
        }
        if (st_item_equal(g, r) && stack_tags_equal(g, r)) {
            r->count += g->count;
            st_set(g, *r);
            continue;
        }
        if (p) {
            player_add_item(p, r);
            if (r->count > 0) player_toss_stack(p, *r, 0);
            else stack_free(r);
        } else {
            stack_free(r);
        }
    }
    /* [items] every decrStackSize / setInventorySlotContents on the matrix is InventoryCrafting's
     * onCraftMatrixChanged: the container's slotChangedCraftingGrid, which a client's container answers with nothing
     * (the server's SPacketSetSlot brings the result) */
    if (c->changed) c->changed(c, cs->first_grid_slot);
    else craft_recompute(cs);
    c->dirty = 1;
}

void craft_return_grid(CraftState *cs, Player *p) {
    for (int i = 0; i < cs->w * cs->h; i++) {
        if (stack_empty(&cs->grid[i])) { stack_free(&cs->grid[i]); continue; }
        ItemStack t = cs->grid[i];
        memset(&cs->grid[i], 0, sizeof cs->grid[i]);
        if (p->dead) player_toss_stack(p, t, 0);
        else player_place_back(p, t);
    }
    stack_free(&cs->result);
    memset(&cs->result, 0, sizeof cs->result);
}

/* ContainerPlayer: EntityPlayer.inventoryContainer, one for the player's whole life. Its result and 2x2 matrix are
 * window 0's slots 0..4, which the server's SPacketSetSlot / SPacketWindowItems write (net_client.c) */
static CraftState g_player_craft = {.w = 2, .h = 2, .first_grid_slot = 1};

ItemStack *inventory_craft_slot(int slot) {
    if (slot == 0) return &g_player_craft.result;
    return slot >= 1 && slot <= 4 ? &g_player_craft.grid[slot - 1] : NULL;
}

/* a new EntityPlayerSP (login, respawn, dimension change) comes with a new, empty ContainerPlayer */
void inventory_craft_reset(void) {
    for (int i = 0; i < 9; i++) stack_free(&g_player_craft.grid[i]);
    stack_free(&g_player_craft.result);
    memset(g_player_craft.grid, 0, sizeof g_player_craft.grid);
    memset(&g_player_craft.result, 0, sizeof g_player_craft.result);
}

/* [items] the world the container's player is in belongs to a client (a server's world, single player's
 * included): Container.slotChangedCraftingGrid returns there without computing anything */
static int client_container(Container *c) {
    Player *p = cplayer(c);
    return p && p->e.world && p->e.world->is_remote;
}

static void player_container_changed(Container *c, int i) {
    if (c->slots[i].inv == INV_CRAFT_MATRIX && !client_container(c)) craft_recompute((CraftState *)c->owner);
}

/* ContainerPlayer.onContainerClosed: the result is cleared, and the matrix goes back to the player - by the server
 * only (clearContainer is guarded by !world.isRemote); the client's matrix empties when the server's slots arrive */
static void player_craft_closed(Game *g) {
    if (g->player && g->player->e.world && g->player->e.world->is_remote) {
        stack_free(&g_player_craft.result);
        memset(&g_player_craft.result, 0, sizeof g_player_craft.result);
        return;
    }
    craft_return_grid(&g_player_craft, g->player);
}

static void player_container_on_take(Container *c, int i, ItemStack *taken) {
    (void)taken;
    if (c->slots[i].kind == SK_CRAFT_RESULT) craft_on_take(c, (CraftState *)c->owner);
}

static int player_container_can_merge(Container *c, int i) { return c->slots[i].inv != INV_CRAFT_RESULT; }

ItemStack transfer_player_inventory(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int eq = equipment_slot_for(&ret);
    int fail;
    if (n == 0) {
        fail = !container_merge(c, s2, 9, 45, 1);
    } else if (n >= 1 && n < 5) {
        fail = !container_merge(c, s2, 9, 45, 0);
    } else if (n >= 5 && n < 9) {
        fail = !container_merge(c, s2, 9, 45, 0);
    } else if (eq >= 0 && eq <= 3 && stack_empty(c->slots[8 - eq].st)) {
        fail = !container_merge(c, s2, 8 - eq, 9 - eq, 0);
    } else if (eq == 4 && stack_empty(c->slots[45].st)) {
        fail = !container_merge(c, s2, 45, 46, 0);
    } else if (n >= 9 && n < 36) {
        fail = !container_merge(c, s2, 36, 45, 0);
    } else if (n >= 36 && n < 45) {
        fail = !container_merge(c, s2, 9, 36, 0);
    } else {
        fail = !container_merge(c, s2, 9, 45, 0);
    }
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s2);
    slot_changed(c, n);
    if (s2->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    ItemStack rest = stack_copy(s2);
    slot_on_take(c, n, s2);
    if (n == 0) {
        /* the leftover of the old result stack is dropped (the slot now holds a freshly crafted result) */
        Player *p = cplayer(c);
        if (p) player_toss_stack(p, rest, 0);
        else stack_free(&rest);
    } else {
        stack_free(&rest);
    }
    return ret;
}

void build_player_container(Container *c, Player *p, CraftState *craft) {
    container_add(c, &craft->result, INV_CRAFT_RESULT, 0, 154, 28, SK_CRAFT_RESULT);
    for (int r = 0; r < 2; r++)
        for (int i = 0; i < 2; i++) container_add(c, &craft->grid[i + r * 2], INV_CRAFT_MATRIX, i + r * 2, 98 + i * 18, 18 + r * 18, SK_NORMAL);
    for (int k = 0; k < 4; k++) {
        int s = container_add(c, &p->armor[3 - k], INV_PLAYER, 36 + (3 - k), 8, 8 + k * 18, SK_ARMOR);
        c->slots[s].armor_type = 3 - k;
    }
    container_add_player_inventory(c, p, 8, 84);
    container_add(c, &p->offhand, INV_PLAYER, 40, 77, 62, SK_OFFHAND);
    c->owner = craft;
    c->transfer = transfer_player_inventory;
    c->changed = player_container_changed;
    c->on_take = player_container_on_take;
    c->can_merge_slot = player_container_can_merge;
}

/* ================================================================== drawing helpers */
void gui_draw_item_with_text(const ItemStack *st, int x, int y, const char *text) {
    if (!st || st->id == 0) return;
    ItemStack tmp = *st;
    if (tmp.count <= 0) tmp.count = 1;
    gui_draw_item(&tmp, x, y);
    if (text) {
        tmp.count = 1;
        gui_draw_item_overlay(&tmp, x, y);
        glDisable(GL_DEPTH_TEST);
        font_draw_shadow(text, (float)(x + 19 - 2 - font_width(text)), (float)(y + 6 + 3), 0xFFFFFF);
    } else {
        gui_draw_item_overlay(&tmp, x, y);
    }
}

void gui_draw_atlas_sprite(const char *name, int x, int y) {
    int idx = models_find_sprite(name);
    if (idx < 0) return;
    const Sprite *sp = models_sprite(idx);
    if (!sp) return;
    glBindTexture(GL_TEXTURE_2D, g_block_atlas.gl_texture);
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBegin(GL_QUADS);
    glTexCoord2f(sp->u0, sp->v1); glVertex2i(x, y + 16);
    glTexCoord2f(sp->u1, sp->v1); glVertex2i(x + 16, y + 16);
    glTexCoord2f(sp->u1, sp->v0); glVertex2i(x + 16, y);
    glTexCoord2f(sp->u0, sp->v0); glVertex2i(x, y);
    glEnd();
    glDisable(GL_BLEND);
}

void cs_draw_label(const char *s, int x, int y) { font_draw(s, (float)x, (float)y, 0x404040); }

/* ================================================================== GuiContainer */
ContainerScreen *container_screen_alloc(int kind) {
    ContainerScreen *cs = xcalloc(1, sizeof *cs);
    container_init(&cs->c, &g_game);
    cs->kind = kind;
    cs->xsize = 176;
    cs->ysize = 166;
    cs->hovered = -1;
    cs->ignore_mouse_up = 1;
    cs->last_click_slot = -2;
    cs->event_button = -1;
    cs->handle_click = cs_default_handle_click;
    return cs;
}

Screen *container_screen_open(ContainerScreen *cs) { return screen_new(&CONTAINER_SCREEN_CLASS, cs); }

void cs_init(Screen *s, Game *g) {
    ContainerScreen *cs = s->data;
    cs->left = (s->width - cs->xsize) / 2;
    cs->top = (s->height - cs->ysize) / 2;
    if (cs->layout) cs->layout(cs, g);
}

int cs_point_in_region(ContainerScreen *cs, int x, int y, int w, int h, int mx, int my) {
    mx -= cs->left;
    my -= cs->top;
    return mx >= x - 1 && mx < x + w + 1 && my >= y - 1 && my < y + h + 1;
}

int cs_slot_at(ContainerScreen *cs, int mx, int my) {
    for (int i = 0; i < cs->c.count; i++)
        if (cs_point_in_region(cs, cs->c.slots[i].x, cs->c.slots[i].y, 16, 16, mx, my)) return i;
    return -1;
}

static int split_contains(ContainerScreen *cs, int slot) {
    for (int i = 0; i < cs->split_count; i++) if (cs->split_slots[i] == slot) return 1;
    return 0;
}

static void split_remove(ContainerScreen *cs, int slot) {
    for (int i = 0; i < cs->split_count; i++)
        if (cs->split_slots[i] == slot) { memmove(cs->split_slots + i, cs->split_slots + i + 1, sizeof(int) * (size_t)(cs->split_count - i - 1)); cs->split_count--; return; }
}

static void update_drag_splitting(ContainerScreen *cs, Game *g) {
    ItemStack *cursor = &g->player->cursor;
    if (stack_empty(cursor) || !cs->drag_splitting) return;
    if (cs->drag_limit == 2) { cs->drag_remnant = stack_max_size(cursor); return; }
    cs->drag_remnant = cursor->count;
    for (int k = 0; k < cs->split_count; k++) {
        int s = cs->split_slots[k];
        ItemStack t = *cursor;
        int existing = stack_empty(cs->c.slots[s].st) ? 0 : cs->c.slots[s].st->count;
        container_compute_stack_size(cs->split_count, cs->drag_limit, &t, existing);
        int lim = stack_max_size(&t), il = slot_item_limit(&cs->c, s, &t);
        if (il < lim) lim = il;
        if (t.count > lim) t.count = lim;
        cs->drag_remnant -= t.count - existing;
    }
}

static const char *const EMPTY_ARMOR_SPRITES[4] = {
    "items/empty_armor_slot_boots", "items/empty_armor_slot_leggings", "items/empty_armor_slot_chestplate", "items/empty_armor_slot_helmet"
};

static void draw_slot(ContainerScreen *cs, Game *g, int i) {
    CSlot *slot = &cs->c.slots[i];
    ItemStack st = *slot->st;
    int highlight = 0, hide = 0;
    char text[16];
    const char *label = NULL;
    ItemStack *cursor = &g->player->cursor;
    if (cs->drag_splitting && split_contains(cs, i) && !stack_empty(cursor)) {
        if (cs->split_count == 1) return;
        if (container_can_add_to_slot(&cs->c, i, cursor, 1) && can_drag_into(&cs->c, i)) {
            st = *cursor;
            highlight = 1;
            container_compute_stack_size(cs->split_count, cs->drag_limit, &st, stack_empty(slot->st) ? 0 : slot->st->count);
            int lim = stack_max_size(&st), il = slot_item_limit(&cs->c, i, &st);
            if (il < lim) lim = il;
            if (st.count > lim) {
                snprintf(text, sizeof text, "\xC2\xA7" "e%d", lim);
                label = text;
                st.count = lim;
            }
        } else {
            split_remove(cs, i);
            update_drag_splitting(cs, g);
        }
    }
    if (stack_empty(&st)) {
        if (slot->kind == SK_ARMOR) { gui_draw_atlas_sprite(EMPTY_ARMOR_SPRITES[slot->armor_type & 3], slot->x, slot->y); hide = 1; }
        else if (slot->kind == SK_OFFHAND) { gui_draw_atlas_sprite("items/empty_armor_slot_shield", slot->x, slot->y); hide = 1; }
    }
    if (hide) return;
    if (highlight) gui_draw_rect(slot->x, slot->y, slot->x + 16, slot->y + 16, 0x80FFFFFFu);
    if (!stack_empty(&st)) gui_draw_item_with_text(&st, slot->x, slot->y, label);
}

void cs_track_mouse_motion(ContainerScreen *cs, Game *g, int mx, int my) {
    if (cs->event_button >= 0 && (plat_mouse_down(cs->event_button) || game_script_button_held(cs->event_button)) &&
        (mx != cs->last_mx || my != cs->last_my)) {
        cs->last_mx = mx;
        cs->last_my = my;
        Screen tmp;
        tmp.cls = &CONTAINER_SCREEN_CLASS;
        tmp.data = cs;
        tmp.width = g->scaled_width;
        tmp.height = g->scaled_height;
        cs_mouse_drag(&tmp, g, mx, my, cs->event_button);
    }
    cs->last_mx = mx;
    cs->last_my = my;
}

void cs_draw_container(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    if (!g->player) return;
    cs_track_mouse_motion(cs, g, mx, my);
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (cs->draw_bg) cs->draw_bg(cs, g, mx, my, partial);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glPushMatrix();
    glTranslatef((float)cs->left, (float)cs->top, 0.0f);
    cs->hovered = -1;
    for (int i = 0; i < cs->c.count; i++) {
        draw_slot(cs, g, i);
        CSlot *s = &cs->c.slots[i];
        if (!cs_point_in_region(cs, s->x, s->y, 16, 16, mx, my)) continue;
        cs->hovered = i;
        glDisable(GL_DEPTH_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        gui_draw_gradient(s->x, s->y, s->x + 16, s->y + 16, 0x80FFFFFFu, 0x80FFFFFFu);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    if (cs->draw_fg) cs->draw_fg(cs, g, mx, my);
    ItemStack *cursor = &g->player->cursor;
    if (!stack_empty(cursor)) {
        ItemStack st = *cursor;
        char text[16];
        const char *label = NULL;
        if (cs->drag_splitting && cs->split_count > 1) {
            st.count = cs->drag_remnant;
            /* GuiContainer.drawScreen sets the label to "§e0" here, but both renderItemAndEffectIntoGUI and
             * renderItemOverlayIntoGUI return immediately for an empty stack, so vanilla draws nothing at all. */
            if (st.count <= 0) { glPopMatrix(); return; }
            (void)text;
        }
        glPushMatrix();
        glTranslatef(0.0f, 0.0f, 232.0f);
        glClear(GL_DEPTH_BUFFER_BIT);
        gui_draw_item_with_text(&st, mx - cs->left - 8, my - cs->top - 8, label);
        glPopMatrix();
    }
    glPopMatrix();
    glDisable(GL_DEPTH_TEST);
    glColor4f(1, 1, 1, 1);
}

void cs_render_hovered_tooltip(ContainerScreen *cs, Game *g, int mx, int my) {
    if (!g->player || !stack_empty(&g->player->cursor) || cs->hovered < 0) return;
    const ItemStack *st = cs->c.slots[cs->hovered].st;
    if (!stack_empty(st)) gui_draw_item_tooltip(g, st, mx, my);
}

void cs_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    gui_draw_default_background(g);
    cs_draw_container(cs, g, mx, my, partial);
    if (cs->draw_post) cs->draw_post(cs, g, mx, my, partial);
    if (!cs->hovered_tooltip || !cs->hovered_tooltip(cs, g, mx, my)) cs_render_hovered_tooltip(cs, g, mx, my);
}

void cs_default_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    /* NetHandlerPlayServer.processClickWindow: a spectator's click is never applied; the server answers with
     * sendAllContents, undoing the client's own slotClick. On the integrated server nothing changes at all. */
    if (!net_active() && g->player && g->player->game_type == 3) return;
    ItemStack r = container_slot_click(&cs->c, slot, button, type);
    if (net_active()) net_send_click_window(0, slot, button, type, net_next_action_number(), &r);
    else tutorial_sp_resync(g->player);   /* processClickWindow: detectAndSendChanges with isChangingQuantityOnly */
    stack_free(&r);
    if (cs->c.dirty && cs->after_click) cs->after_click(cs, g);
    cs->c.dirty = 0;
}

static int clicked_outside(ContainerScreen *cs, int mx, int my) {
    if (cs->clicked_outside) return cs->clicked_outside(cs, mx, my);
    return mx < cs->left || my < cs->top || mx >= cs->left + cs->xsize || my >= cs->top + cs->ysize;
}

static int pick_button(void) { return g_options.keys[KB_PICK_ITEM].code + 100; }

void cs_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    if (!g->player) return;
    /* --- recipe book agent: GuiRecipeBook.mouseClicked runs before the slots --- */
    if (cs->pre_click && cs->pre_click(cs, g, mx, my, button)) return;
    /* GuiContainer.mouseClicked: super.mouseClicked first - [forgegui4] the loop over buttonList, for a screen whose own
     * buttons (none) did not run it: the mods' (GuiContainer's actionPerformed is GuiScreen's: nothing) */
    if (screen_mods_press(mx, my, NULL) == 2) return;
    /* [forgegui5] then the slot code, whatever the loop did - but not over a container an action closed (GuiBeacon's
     * confirm / cancel, a handler's screen): vanilla's goes on to it over the closed window, where those buttons
     * (inside the gui, over no slot) click nothing; only a mod's button placed over a slot or outside the gui would
     * click there - a window the server has closed, which it drops - and the engine's container is closed */
    if (screen_press_keeps(s) && g->screen != s) return;
    cs->event_button = button;
    cs->last_mx = mx;
    cs->last_my = my;
    int pick = button == pick_button();
    int slot = cs_slot_at(cs, mx, my);
    double now = plat_time();
    cs->double_click = cs->last_click_slot == slot && now - cs->last_click_time < 0.25 && cs->last_click_button == button;
    cs->ignore_mouse_up = 0;
    if (button == 0 || button == 1 || pick) {
        int outside = clicked_outside(cs, mx, my);
        int n = slot >= 0 ? slot : -1;
        if (outside) n = -999;
        if (n != -1 && !cs->drag_splitting) {
            if (stack_empty(&g->player->cursor)) {
                if (pick) {
                    cs->handle_click(cs, g, n, button, CT_CLONE);
                } else {
                    int shift = n != -999 && shift_down();
                    int type = CT_PICKUP;
                    if (shift) {
                        stack_free(&cs->shift_clicked);
                        cs->shift_clicked = slot >= 0 && !stack_empty(cs->c.slots[slot].st) ? stack_copy(cs->c.slots[slot].st) : stack_make(0, 0, 0);
                        type = CT_QUICK_MOVE;
                    } else if (n == -999) {
                        type = CT_THROW;
                    }
                    cs->handle_click(cs, g, n, button, type);
                }
                cs->ignore_mouse_up = 1;
            } else {
                cs->drag_splitting = 1;
                cs->drag_button = button;
                cs->split_count = 0;
                if (button == 0) cs->drag_limit = 0;
                else if (button == 1) cs->drag_limit = 1;
                else if (pick) cs->drag_limit = 2;
            }
        }
    }
    cs->last_click_slot = slot;
    cs->last_click_time = now;
    cs->last_click_button = button;
}

void cs_mouse_drag(Screen *s, Game *g, int mx, int my, int button) {
    (void)button;
    ContainerScreen *cs = s->data;
    if (!g->player) return;
    int slot = cs_slot_at(cs, mx, my);
    ItemStack *cursor = &g->player->cursor;
    if (cs->drag_splitting && slot >= 0 && !stack_empty(cursor) && (cursor->count > cs->split_count || cs->drag_limit == 2) &&
        container_can_add_to_slot(&cs->c, slot, cursor, 1) && slot_is_valid(&cs->c, slot, cursor) && can_drag_into(&cs->c, slot) &&
        !split_contains(cs, slot)) {
        cs->split_slots[cs->split_count++] = slot;
        update_drag_splitting(cs, g);
    }
}

void cs_mouse_up(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    if (!g->player) return;
    /* GuiInventory.mouseReleased: "if (this.buttonClicked) this.buttonClicked = false; else super.mouseReleased" */
    if (cs->book_button_clicked) { cs->book_button_clicked = 0; return; }
    if (button == cs->event_button) cs->event_button = -1;
    int slot = cs_slot_at(cs, mx, my);
    int outside = clicked_outside(cs, mx, my);
    int n = slot >= 0 ? slot : -1;
    if (outside) n = -999;
    ItemStack *cursor = &g->player->cursor;
    if (cs->double_click && slot >= 0 && button == 0 && can_merge_slot(&cs->c, slot)) {
        if (shift_down()) {
            if (!stack_empty(&cs->shift_clicked)) {
                for (int i = 0; i < cs->c.count; i++) {
                    if (!slot_can_take(&cs->c, i) || stack_empty(cs->c.slots[i].st) || cs->c.slots[i].inv != cs->c.slots[slot].inv ||
                        !container_can_add_to_slot(&cs->c, i, &cs->shift_clicked, 1)) continue;
                    cs->handle_click(cs, g, i, button, CT_QUICK_MOVE);
                }
            }
        } else {
            cs->handle_click(cs, g, n, button, CT_PICKUP_ALL);
        }
        cs->double_click = 0;
        cs->last_click_time = 0;
    } else {
        if (cs->drag_splitting && cs->drag_button != button) {
            cs->drag_splitting = 0;
            cs->split_count = 0;
            cs->ignore_mouse_up = 1;
            return;
        }
        if (cs->ignore_mouse_up) {
            cs->ignore_mouse_up = 0;
            return;
        }
        if (cs->drag_splitting && cs->split_count > 0) {
            int limit = cs->drag_limit;
            int slots[MAX_SLOTS], count = cs->split_count;
            memcpy(slots, cs->split_slots, sizeof(int) * (size_t)count);
            cs->handle_click(cs, g, -999, 0 | (limit & 3) << 2, CT_QUICK_CRAFT);
            for (int i = 0; i < count; i++) cs->handle_click(cs, g, slots[i], 1 | (limit & 3) << 2, CT_QUICK_CRAFT);
            cs->handle_click(cs, g, -999, 2 | (limit & 3) << 2, CT_QUICK_CRAFT);
        } else if (!stack_empty(cursor)) {
            if (button == pick_button()) {
                cs->handle_click(cs, g, n, button, CT_CLONE);
            } else {
                int shift = n != -999 && shift_down();
                if (shift) {
                    stack_free(&cs->shift_clicked);
                    cs->shift_clicked = slot >= 0 && !stack_empty(cs->c.slots[slot].st) ? stack_copy(cs->c.slots[slot].st) : stack_make(0, 0, 0);
                }
                cs->handle_click(cs, g, n, button, shift ? CT_QUICK_MOVE : CT_PICKUP);
            }
        }
    }
    if (g->player && stack_empty(&g->player->cursor)) cs->last_click_time = 0;
    cs->drag_splitting = 0;
}

/* GuiContainer.checkHotbarKeys */
static int check_hotbar_keys(ContainerScreen *cs, Game *g, int key) {
    if (stack_empty(&g->player->cursor) && cs->hovered >= 0) {
        for (int i = 0; i < 9; i++) {
            if (key != g_options.keys[KB_HOTBAR_1 + i].code) continue;
            cs->handle_click(cs, g, cs->hovered, i, CT_SWAP);
            return 1;
        }
    }
    return 0;
}

void cs_key(Screen *s, Game *g, int key, uint32_t chr) {
    ContainerScreen *cs = s->data;
    if (!g->player) return;
    /* --- recipe book agent: the recipe search field gets the key first --- */
    if (cs->pre_key && cs->pre_key(cs, g, key, chr)) return;
    if (!key || chr) return;
    if (key == KEY_ESCAPE || key == g_options.keys[KB_INVENTORY].code) {
        game_display_screen(g, NULL);
        return;
    }
    check_hotbar_keys(cs, g, key);
    if (cs->hovered >= 0 && !stack_empty(cs->c.slots[cs->hovered].st)) {
        if (key == g_options.keys[KB_PICK_ITEM].code) cs->handle_click(cs, g, cs->hovered, 0, CT_CLONE);
        else if (key == g_options.keys[KB_DROP].code) cs->handle_click(cs, g, cs->hovered, ctrl_down() ? 1 : 0, CT_THROW);
    }
}

void cs_tick(Screen *s, Game *g) {
    ContainerScreen *cs = s->data;
    if (!g->player || g->player->dead || g->player->e.isDead) {
        game_display_screen(g, NULL);
        return;
    }
    if (cs->on_tick && cs->on_tick(cs, g)) return;
}

/* GuiContainer.onGuiClosed: Container.onContainerClosed (and the window's close for a server's) */
void cs_closed(Screen *s, Game *g) {
    ContainerScreen *cs = s->data;
    if (!cs) return;
    if (g->player) {
        /* Container.onContainerClosed: drop the stack held by the mouse */
        if (!stack_empty(&g->player->cursor)) {
            ItemStack t = g->player->cursor;
            memset(&g->player->cursor, 0, sizeof t);
            player_toss_stack(g->player, t, 0);
        }
        if (cs->on_close) cs->on_close(cs, g);
        if (net_active()) net_send_close_window(0);
    }
}

void cs_close(Screen *s, Game *g) {
    ContainerScreen *cs = s->data;
    (void)g;
    if (!cs) return;
    stack_free(&cs->shift_clicked);
    free(cs->ext);
    free(cs);
    s->data = NULL;
}

static void cs_wheel(Screen *s, Game *g, int delta) { (void)s; (void)g; (void)delta; }

const ScreenClass CONTAINER_SCREEN_CLASS = {
    "GuiContainer", cs_init, cs_draw, cs_tick, cs_key, cs_mouse_down, cs_mouse_up, cs_mouse_drag, cs_wheel, cs_close, 0, cs_closed};

/* ================================================================== GuiInventory (survival) */
Screen *screen_creative_inventory(void);

/* --- recipe book agent: GuiInventory's GuiRecipeBook (button id 10 at guiLeft + 104, height/2 - 22) --- */
#define INV_TEXTURE "textures/gui/container/inventory.png"
static RecipeBook *g_inventory_book;

static void inventory_book_button_pos(ContainerScreen *cs, Game *g, int *x, int *y) {
    *x = cs->left + 104;
    *y = g->scaled_height / 2 - 22;
}

/* InventoryEffectRenderer.drawActivePotionEffects: one 140x32 panel per active effect left of the window */
static void draw_effect_panels(Game *g, int gui_left, int gui_top) {
    GuiEffect eff[32];
    int n = gui_player_effects(g, eff, 32);
    if (n == 0) return;
    int x = gui_left - 124, y = gui_top;
    int step = n > 5 ? 132 / (n - 1) : 33;
    for (int i = 0; i < n; i++) {
        glColor4f(1, 1, 1, 1);
        tex_bind(INV_TEXTURE);
        gui_draw_tex(x, y, 0, 166, 140, 32);
        int icon = gui_potion_icon_index(eff[i].potion);
        if (icon >= 0) gui_draw_tex(x + 6, y + 7, icon % 8 * 18, 198 + icon / 8 * 18, 18, 18);
        /* Forge: Potion.renderInventoryEffect, a mod's potion drawing its own icon */
        if (potion_is_mod(eff[i].potion))
            g_mod_potion_hooks->draw(eff[i].potion, eff[i].duration, eff[i].amplifier, eff[i].ambient, x, y, 1.0f, 1);
        char name[160], dur[16];
        snprintf(name, sizeof name, "%s", i18n(potion_name(eff[i].potion)));
        if (eff[i].amplifier >= 1 && eff[i].amplifier <= 3) {
            char key[32];
            snprintf(key, sizeof key, "enchantment.level.%d", eff[i].amplifier + 1);
            size_t l = strlen(name);
            snprintf(name + l, sizeof name - l, " %s", i18n(key));
        }
        font_draw_shadow(name, (float)(x + 10 + 18), (float)(y + 6), 0xFFFFFF);
        font_draw_shadow(gui_potion_duration_string(eff[i].duration, dur, sizeof dur), (float)(x + 10 + 18), (float)(y + 6 + 10), 0x7F7F7F);
        y += step;
    }
}

static void inventory_layout(ContainerScreen *cs, Game *g) {
    int bx, by;
    if (!g_inventory_book) return;
    cs->left = recipe_book_layout(g_inventory_book, cs, g, g->scaled_width, g->scaled_height);
    inventory_book_button_pos(cs, g, &bx, &by);
    cs_book_button_init(cs, bx, by);
}

/* GuiInventory.actionPerformed: the recipe button toggles the book ([forgegui3] a mod's button of its id too) */
static void inventory_book_action(Screen *s, Game *g, Button *act) {
    ContainerScreen *cs = s->data;
    if (act->id != 10) return;
    recipe_book_toggle(g_inventory_book, cs, g);
    inventory_book_button_pos(cs, g, &cs->book_button.x, &cs->book_button.y);
    cs->book_button_clicked = 1;   /* this.buttonClicked = true */
}

/* GuiInventory.mouseClicked: the recipe book first; it taking the press, or a narrow screen's open book, returns before
 * super.mouseClicked - [forgegui4] no button of the list is pressed then, the mods' neither; then the buttons */
static int inventory_pre_click(ContainerScreen *cs, Game *g, int mx, int my, int button) {
    if (!g_inventory_book) return 0;
    int r = recipe_book_mouse_down(g_inventory_book, cs, g, mx, my, button);
    if (r == 1 || (recipe_book_narrow(g_inventory_book) && recipe_book_visible(g_inventory_book))) { screen_press_consumed(); return 1; }
    /* super.mouseClicked: the loop, then - [forgegui5] whatever it did - the slot code (cs_mouse_down), with guiLeft
     * where a toggled book left it */
    if (cs_book_button_press(cs, mx, my, button, inventory_book_action) == 2) return 1;
    return 0;
}

/* GuiInventory.handleMouseClick: GuiContainer's (the window click), then recipeBookGui.slotClicked(slot) - the ghost
 * recipe dropped for a click on a slot (not on none: -999 outside the window) numbered up to 9 */
static void inventory_handle_click(ContainerScreen *cs, Game *g, int slot, int button, int type) {
    cs_default_handle_click(cs, g, slot, button, type);
    if (slot >= 0) recipe_book_slot_clicked(g_inventory_book, slot);
}

static int inventory_pre_key(ContainerScreen *cs, Game *g, int key, uint32_t chr) {
    return g_inventory_book && recipe_book_key(g_inventory_book, cs, g, key, chr);
}

static void inventory_draw_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)mx; (void)my; (void)partial;
    if (g_inventory_book) recipe_book_draw(g_inventory_book, cs, g, mx, my);
    tex_bind(INV_TEXTURE);
    glColor4f(1, 1, 1, 1);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    if (g_inventory_book) cs_book_button_draw(cs, INV_TEXTURE, 178, 0, mx, my);
    render_player_inventory_preview(g->player, cs->left + 51, cs->top + 75, 30,
                                    (float)(cs->left + 51) - (float)mx, (float)(cs->top + 75 - 50) - (float)my);
}

static void inventory_draw_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    cs_draw_label(i18n("container.crafting"), 97, 8);
    glPushMatrix();                                  /* cs_draw_container is translated by guiLeft/guiTop */
    glTranslatef((float)-cs->left, (float)-cs->top, 0.0f);
    /* GuiInventory: hasActivePotionEffects = !recipeBook.isVisible() */
    if (!g_inventory_book || !recipe_book_visible(g_inventory_book)) draw_effect_panels(g, cs->left, cs->top);
    if (!g_inventory_book) { glPopMatrix(); return; }
    recipe_book_draw_ghost(g_inventory_book, cs, g);
    recipe_book_draw_tooltip(g_inventory_book, cs, g, mx, my);
    glPopMatrix();
}

static int inventory_tick(ContainerScreen *cs, Game *g) {
    if (g->player->is_creative) {
        game_display_screen(g, screen_creative_inventory());
        return 1;
    }
    if (g_inventory_book) recipe_book_tick(g_inventory_book, cs, g);
    return 0;
}

static void inventory_close(ContainerScreen *cs, Game *g) {
    (void)cs;
    player_craft_closed(g);
    recipe_book_free(g_inventory_book);
    g_inventory_book = NULL;
}

static Screen *screen_survival_inventory(void) {
    Game *g = &g_game;
    ContainerScreen *cs = container_screen_alloc(-1);
    g_player_craft.w = g_player_craft.h = 2;
    g_player_craft.first_grid_slot = 1;
    build_player_container(&cs->c, g->player, &g_player_craft);
    recipe_book_free(g_inventory_book);
    g_inventory_book = recipe_book_create(&g_player_craft);
    cs->draw_bg = inventory_draw_bg;
    cs->draw_fg = inventory_draw_fg;
    cs->on_tick = inventory_tick;
    cs->on_close = inventory_close;
    cs->layout = inventory_layout;
    cs->pre_click = inventory_pre_click;
    cs->pre_key = inventory_pre_key;
    cs->handle_click = inventory_handle_click;
    return container_screen_open(cs);
}

Screen *screen_inventory(void) {
    Game *g = &g_game;
    if (g->player && g->player->is_creative) return screen_creative_inventory();
    return screen_survival_inventory();
}

/* ================================================================== GuiContainerCreative */
typedef struct { int id, damage, tabs, kind; const char *arg; } CreativeEntry;
enum { CK_PLAIN, CK_POTION, CK_SPAWN_EGG, CK_ENCH_BOOK, CK_FIREWORK };
#define TB(n) (1 << (n))
#include "creative_items.inc"
#define N_CREATIVE ((int)(sizeof CREATIVE_ITEMS / sizeof CREATIVE_ITEMS[0]))

enum { TAB_BUILDING, TAB_DECORATIONS, TAB_REDSTONE, TAB_TRANSPORT, TAB_HOTBAR, TAB_SEARCH, TAB_MISC, TAB_FOOD, TAB_TOOLS,
       TAB_COMBAT, TAB_BREWING, TAB_INVENTORY };
static const char *const TAB_LABELS[12] = {"buildingBlocks", "decorations", "redstone", "transportation", "hotbar", "search",
                                           "misc", "food", "tools", "combat", "brewing", "inventory"};

static int g_selected_tab = TAB_BUILDING;

/* GuiContainerCreative.getSelectedTabIndex: the tab the creative screen shows (it is remembered while it is shut) */
int gui_creative_selected_tab(void) { return g_selected_tab; }

static const ModCreative *mod_creative(void);

/* Item.getCreativeTab of an item: the tab its creative entries are on (search aside), -1 for none (a command block,
 * a barrier); a mod's item, the tab the mod put it on */
int gui_item_creative_tab(int item_id) {
    for (int i = 0; i < N_CREATIVE; i++) {
        if (CREATIVE_ITEMS[i].id != item_id) continue;
        int tabs = CREATIVE_ITEMS[i].tabs & ~TB(TAB_SEARCH);
        for (int t = 0; t < 12; t++) if (tabs & TB(t)) return t;
    }
    const ModCreative *mc = mod_creative();
    for (int i = 0; i < mc->item_count; i++) if (mc->items[i].item_id == item_id) return mc->items[i].tab;
    return -1;
}

/* Item.getSubItems(CreativeTabs.SEARCH): the metadata of each of an item's creative stacks, in order */
int gui_item_sub_damages(int item_id, int *out, int max) {
    int n = 0;
    for (int i = 0; i < N_CREATIVE && n < max; i++)
        if (CREATIVE_ITEMS[i].id == item_id && (CREATIVE_ITEMS[i].tabs & ~TB(TAB_SEARCH))) out[n++] = CREATIVE_ITEMS[i].damage;
    const ModCreative *mc = mod_creative();
    for (int i = 0; i < mc->item_count && n < max; i++) if (mc->items[i].item_id == item_id) out[n++] = mc->items[i].damage;
    return n;
}
static ItemStack g_basic_inv[45];

/* ---- mods in the creative menu ------------------------------------------------------------------------------
 * A mod puts its items on one of the twelve tabs above or on a tab of its own; mods.h has the model and why the
 * default is a tab of its own. The tabs of its own are numbered from MOD_TAB_FIRST (= 12) and Forge's answer to
 * "a screen with room for twelve" is pages, which is what this is:
 *
 *   page 0        vanilla's twelve tabs, in vanilla's positions. This is the whole screen when no mod added one,
 *                 and it is then identical, button for button, to the screen before any of this existed.
 *   page 1, 2...  ten mod tabs each, in the ten positions that are not the right-hand column, plus search and
 *                 inventory, which stay in the right-hand column on every page so they are always one click away.
 *
 * The < and > buttons above the window appear only when there is more than one page, i.e. only when a mod added
 * a tab, so nothing new is drawn in a game with no mods.
 */
#define MOD_TABS_PER_PAGE 10

const ModCreative *(*g_mods_creative_hook)(void);   /* mods.h; NULL in a program with no mod loader */

static const ModCreative *mod_creative(void) {
    static const ModCreative empty;
    return g_mods_creative_hook ? g_mods_creative_hook() : &empty;
}

static int mod_tab_count(void) { return mod_creative()->tab_count; }

Nbt *nbt_clone(const Nbt *t);   /* item.c */

/* a mod's creative entry as a stack: its subtype and its tag */
static ItemStack mod_entry_stack(const ModCreativeItem *e) {
    ItemStack st = stack_make(e->item_id, 1, e->damage);
    if (e->tag) st.tag = nbt_clone(e->tag);
    return st;
}

static int creative_pages(void) {
    int n = mod_tab_count();
    return n ? 1 + (n + MOD_TABS_PER_PAGE - 1) / MOD_TABS_PER_PAGE : 1;
}

static int tab_page(int tab) { return tab < 12 ? 0 : 1 + (tab - MOD_TAB_FIRST) / MOD_TABS_PER_PAGE; }

static int g_tab_page;      /* the page the tab strip is showing; 0 unless a mod added a tab */

typedef struct {
    float scroll;
    int scrolling, was_clicking;
    TextField search;
    int search_visible, clear_search, swallow_char;
    ItemStack *items;
    int item_count, item_cap;
    int destroy_slot;
    int has_effects;        /* InventoryEffectRenderer.hasActivePotionEffects */
    Button prev_page, next_page;   /* only when a mod added a tab: see MOD_TABS_PER_PAGE above */
} CreativeExt;

static const char *tab_background(int tab) {
    return tab == TAB_SEARCH ? "textures/gui/container/creative_inventory/tab_item_search.png"
         : tab == TAB_INVENTORY ? "textures/gui/container/creative_inventory/tab_inventory.png"
         : "textures/gui/container/creative_inventory/tab_items.png";
}
/* Position in the strip. A vanilla tab keeps vanilla's: six columns, top row 0..5 and bottom row 6..11. A mod
 * tab takes one of the ten positions a page leaves free - five on top, five below - and never the right-hand
 * column, which belongs to search and inventory on every page. */
static int tab_column(int tab) { return tab < 12 ? tab % 6 : (tab - MOD_TAB_FIRST) % MOD_TABS_PER_PAGE % 5; }
static int tab_top_row(int tab) { return tab < 12 ? tab < 6 : (tab - MOD_TAB_FIRST) % MOD_TABS_PER_PAGE < 5; }
static int tab_right(int tab) { return tab < 12 && tab_column(tab) == 5; }
static int tab_has_scrollbar(int tab) { return tab != TAB_INVENTORY; }
static int tab_has_title(int tab) { return tab != TAB_INVENTORY; }

/* The tabs the current page shows, in strip order. Page 0 is vanilla's twelve and nothing else, so every loop
 * below walks exactly 0..11 in a game with no mods. */
static int page_tabs(int *out, int max) {
    int n = 0;
    if (g_tab_page <= 0) {
        for (int t = 0; t < 12 && n < max; t++) out[n++] = t;
        return n;
    }
    for (int k = 0; k < MOD_TABS_PER_PAGE && n < max; k++) {
        int t = MOD_TAB_FIRST + (g_tab_page - 1) * MOD_TABS_PER_PAGE + k;
        if (t - MOD_TAB_FIRST >= mod_tab_count()) break;
        out[n++] = t;
    }
    if (n < max) out[n++] = TAB_SEARCH;
    if (n < max) out[n++] = TAB_INVENTORY;
    return n;
}

/* itemGroup.<name>, vanilla's key for a tab title. A mod tab is keyed on the mod's own tab id and mods_lang put
 * the label the mod gave under it, so a mod that ships a .lang file overrides it like any other string. */
static void tab_label_key(int tab, char *out, size_t len) {
    const ModCreative *mc = mod_creative();
    int n = tab - MOD_TAB_FIRST;
    if (tab < 12) snprintf(out, len, "itemGroup.%s", TAB_LABELS[tab]);
    else if (n >= 0 && n < mc->tab_count) snprintf(out, len, "itemGroup.%s", mc->tabs[n].id);
    else snprintf(out, len, "itemGroup.misc");
}

static ItemStack tab_icon_stack(int tab) {
    const ModCreative *mc = mod_creative();
    int n = tab - MOD_TAB_FIRST;
    if (tab < 12) return stack_make(CREATIVE_TAB_ICONS[tab].icon_id, 1, CREATIVE_TAB_ICONS[tab].icon_damage);
    if (n >= 0 && n < mc->tab_count && mc->tabs[n].icon_item) return stack_make(mc->tabs[n].icon_item, 1, 0);
    return stack_make(0, 0, 0);
}

static ItemStack creative_make_stack(const CreativeEntry *e) {
    ItemStack st = stack_make(e->id, 1, e->damage);
    if (e->kind == CK_PLAIN || !e->arg) return st;
    st.tag = nbt_new(TAG_COMPOUND, "tag");
    switch (e->kind) {
    case CK_POTION: nbt_set_string(st.tag, "Potion", e->arg); break;
    case CK_SPAWN_EGG: {
        Nbt *et = nbt_add(st.tag, nbt_new(TAG_COMPOUND, "EntityTag"));
        nbt_set_string(et, "id", e->arg);
        break;
    }
    case CK_ENCH_BOOK: {
        int id = 0, lvl = 1;
        sscanf(e->arg, "%d:%d", &id, &lvl);
        Nbt *list = nbt_add(st.tag, nbt_new(TAG_LIST, "StoredEnchantments"));
        list->list_type = TAG_COMPOUND;
        Nbt *c = nbt_new(TAG_COMPOUND, NULL);
        nbt_set_int(c, TAG_SHORT, "id", id);
        nbt_set_int(c, TAG_SHORT, "lvl", lvl);
        nbt_add(list, c);
        break;
    }
    case CK_FIREWORK: {
        Nbt *fw = nbt_add(st.tag, nbt_new(TAG_COMPOUND, "Fireworks"));
        nbt_set_int(fw, TAG_BYTE, "Flight", atoi(e->arg));
        break;
    }
    default: break;
    }
    return st;
}

static void creative_clear_items(CreativeExt *x) {
    for (int i = 0; i < x->item_count; i++) stack_free(&x->items[i]);
    x->item_count = 0;
}

static void creative_push(CreativeExt *x, ItemStack st) {
    if (x->item_count == x->item_cap) {
        x->item_cap = x->item_cap ? x->item_cap * 2 : 256;
        x->items = xrealloc(x->items, sizeof(ItemStack) * (size_t)x->item_cap);
    }
    x->items[x->item_count++] = st;
}

static void creative_scroll_to(CreativeExt *x, float f) {
    int rows = (x->item_count + 9 - 1) / 9 - 5;
    int start = (int)((double)(f * (float)rows) + 0.5);
    if (start < 0) start = 0;
    for (int i = 0; i < 5; i++) {
        for (int j = 0; j < 9; j++) {
            int k = j + (i + start) * 9;
            ItemStack *dst = &g_basic_inv[j + i * 9];
            stack_free(dst);
            *dst = k >= 0 && k < x->item_count && !stack_empty(&x->items[k]) ? stack_copy(&x->items[k]) : stack_make(0, 0, 0);
        }
    }
}

static int creative_can_scroll(CreativeExt *x) { return x->item_count > 45; }

static int creative_needs_scrollbars(CreativeExt *x) {
    return g_selected_tab != TAB_INVENTORY && tab_has_scrollbar(g_selected_tab) && creative_can_scroll(x);
}

static void str_lower(char *s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

/* SearchTreeManager.ITEMS: a stack matches when the lower-cased query is a substring of one of its tooltip lines
 * (ItemStack.getTooltip with the NORMAL flag, formatting stripped, trimmed) or, when the query contains ':', of its
 * registry id "minecraft:name" */
static int creative_search_match(const ItemStack *st, const char *query) {
    static char lines[40][256];
    int adv = g_options.advanced_tooltips;
    g_options.advanced_tooltips = 0;
    int n = gui_item_tooltip_lines(st, lines, 40);
    g_options.advanced_tooltips = adv;
    for (int i = 0; i < n; i++) {
        char plain[256];
        size_t k = 0;
        for (const char *p = lines[i]; *p && k + 1 < sizeof plain; p++) {
            if ((uint8_t)p[0] == 0xC2 && (uint8_t)p[1] == 0xA7) { p += p[2] ? 2 : 1; continue; }
            plain[k++] = *p;
        }
        plain[k] = 0;
        str_lower(plain);
        if (strstr(plain, query)) return 1;
    }
    if (strchr(query, ':')) {
        const Item *it = item_by_id(st->id);
        const char *name = it ? it->name : "";
        char reg[160];
        /* a mod item's registry name already carries its namespace ("examplemod:copper_ingot"); only vanilla's
         * bare names need "minecraft:" put in front of them */
        if (strchr(name, ':')) snprintf(reg, sizeof reg, "%s", name);
        else snprintf(reg, sizeof reg, "minecraft:%s", name);
        str_lower(reg);
        if (strstr(reg, query)) return 1;
    }
    return 0;
}

/* a stack the mods put between two of vanilla's (mods_reg.c: their potion types, their enchantments' books) */
typedef struct { CreativeExt *x; const char *query; } CreativeMore;
static void creative_more(void *ctx, ItemStack st) {
    CreativeMore *m = ctx;
    if (m->query && m->query[0] && !creative_search_match(&st, m->query)) { stack_free(&st); return; }
    creative_push(m->x, st);
}

static void creative_update_search(CreativeExt *x) {
    creative_clear_items(x);
    char query[256];
    snprintf(query, sizeof query, "%s", x->search.text);
    str_lower(query);
    CreativeMore more = {x, query};
    const CreativeEntry *prev = NULL;
    for (int i = 0; i < N_CREATIVE; i++) {
        const CreativeEntry *e = &CREATIVE_ITEMS[i];
        if (!(e->tabs & TB(TAB_SEARCH)) || !item_by_id(e->id)) continue;
        if (prev) mods_reg_creative_between(TAB_SEARCH, prev->id, prev->arg, e->id, e->arg, creative_more, &more);
        prev = e;
        ItemStack st = creative_make_stack(e);
        if (query[0] && !creative_search_match(&st, query)) { stack_free(&st); continue; }
        creative_push(x, st);
    }
    if (prev) mods_reg_creative_between(TAB_SEARCH, prev->id, prev->arg, -1, NULL, creative_more, &more);
    /* Every mod item is in the search tab whichever tab it lives on, the way vanilla's are: the search tree is
     * built from all of them and not from one tab's contents. */
    {
        const ModCreative *mc = mod_creative();
        for (int i = 0; i < mc->item_count; i++) {
            ItemStack st;
            if (!item_by_id(mc->items[i].item_id)) continue;
            st = mod_entry_stack(&mc->items[i]);
            if (query[0] && !creative_search_match(&st, query)) { stack_free(&st); continue; }
            creative_push(x, st);
        }
    }
    x->scroll = 0.0f;
    creative_scroll_to(x, 0.0f);
}

/* PlayerControllerMP.sendSlotPacket / sendPacketDropItem: CPacketCreativeInventoryAction, only in creative mode */
static void creative_send_slot(Game *g, const ItemStack *st, int slot) {
    if (net_active() && g->player && g->player->game_type == 1) net_send_creative_slot(slot, st);
}
static void creative_send_drop(Game *g, const ItemStack *st) {
    if (!stack_empty(st)) creative_send_slot(g, st, -1);
}

/* The client's ContainerPlayer.inventoryItemStacks: what Container.detectAndSendChanges last saw. The CreativeCrafting
 * listener the creative screen adds turns every change into sendSlotPacket; a new player object (respawn, dimension
 * change) starts with an all-empty list, like a new ContainerPlayer. */
static ItemStack g_inv_seen[46];
static const Player *g_inv_seen_owner;

static void creative_detect_and_send(Game *g) {
    Player *p = g->player;
    if (!p) return;
    if (g_inv_seen_owner != p) {
        for (int i = 0; i < 46; i++) stack_free(&g_inv_seen[i]);
        memset(g_inv_seen, 0, sizeof g_inv_seen);
        g_inv_seen_owner = p;
    }
    Container tmp;
    container_init(&tmp, g);
    build_player_container(&tmp, p, &g_player_craft);
    for (int i = 0; i < tmp.count && i < 46; i++) {
        const ItemStack *st = tmp.slots[i].st;
        const ItemStack *seen = &g_inv_seen[i];
        int equal = stack_empty(st) ? stack_empty(seen)                               /* ItemStack.areItemStacksEqual */
                  : !stack_empty(seen) && st->id == seen->id && st->count == seen->count && st->damage == seen->damage &&
                    stack_tags_equal(st, seen);
        if (equal) continue;
        stack_free(&g_inv_seen[i]);
        g_inv_seen[i] = stack_empty(st) ? stack_make(0, 0, 0) : stack_copy(st);
        creative_send_slot(g, &g_inv_seen[i], i);
    }
}

static int creative_can_merge(Container *c, int i) { return c->slots[i].y > 90; }
static int creative_can_drag(Container *c, int i) {
    return c->slots[i].inv == INV_PLAYER || (c->slots[i].y > 90 && c->slots[i].x <= 162);
}

static ItemStack creative_transfer(Container *c, int n) {
    if (n >= c->count - 9 && n < c->count && !stack_empty(c->slots[n].st)) slot_put(c, n, stack_make(0, 0, 0));
    return stack_make(0, 0, 0);
}

/* ------------------------------------------------------------------ CreativeSettings
 * The nine saved hotbars (HotbarSnapshot), kept in <game dir>/hotbar.nbt: a compound whose lists "0" .. "8" hold
 * each one's nine ItemStack compounds, read once when the game starts and written whenever one is saved. */
static ItemStack g_hotbars[9][9];

void creative_settings_read(Game *g) {
    char path[1300];
    snprintf(path, sizeof path, "%s/hotbar.nbt", g->game_dir);
    Nbt *root = nbt_load_gzip(path);
    if (!root) return;   /* (no file: nine empty snapshots) */
    for (int i = 0; i < 9; i++) {
        char key[4];
        snprintf(key, sizeof key, "%d", i);
        const Nbt *list = nbt_get(root, key);   /* getTagList(key, 10): empty unless a list of compounds */
        if (list && (list->type != TAG_LIST || (list->count && list->list_type != TAG_COMPOUND))) list = NULL;
        for (int j = 0; j < 9; j++) {   /* fromTag: getCompoundTagAt(j), an empty compound past the end */
            stack_free(&g_hotbars[i][j]);
            g_hotbars[i][j] = list && j < list->count ? stack_from_nbt(list->children[j]) : stack_make(0, 0, 0);
        }
    }
    nbt_free(root);
}

static void creative_settings_write(Game *g) {
    char path[1300];
    snprintf(path, sizeof path, "%s/hotbar.nbt", g->game_dir);
    Nbt *root = nbt_new(TAG_COMPOUND, "");
    for (int i = 0; i < 9; i++) {
        char key[4];
        snprintf(key, sizeof key, "%d", i);
        Nbt *list = nbt_add(root, nbt_new(TAG_LIST, key));
        list->list_type = TAG_COMPOUND;
        for (int j = 0; j < 9; j++) nbt_add(list, stack_to_nbt(&g_hotbars[i][j], NULL));   /* createTag */
    }
    if (!nbt_save_gzip(path, root)) log_warn("Failed to save creative mode options");
    nbt_free(root);
}

static int hotbar_snapshot_empty(int n) {
    for (int j = 0; j < 9; j++) if (!stack_empty(&g_hotbars[n][j])) return 0;
    return 1;
}

/* GuiContainerCreative.handleHotbarSnapshots: with the load key held, hotbar key n puts snapshot n into the hotbar
 * (each slot sent as CPacketCreativeInventoryAction); with the save key held it keeps the hotbar as snapshot n,
 * says so in the action bar and writes the file */
void gui_handle_hotbar_snapshot(Game *g, int n, int load, int save) {
    Player *p = g->player;
    if (!p || n < 0 || n > 8) return;
    if (load) {
        for (int i = 0; i < 9; i++) {
            ItemStack st = stack_copy(&g_hotbars[n][i]);
            stack_free(&p->main[i]);
            p->main[i] = st;
            if (net_active() && p->game_type == 1) net_send_creative_slot(36 + i, &p->main[i]);   /* sendSlotPacket */
        }
    } else if (save) {
        for (int i = 0; i < 9; i++) {
            stack_free(&g_hotbars[n][i]);
            g_hotbars[n][i] = stack_copy(&p->main[i]);
        }
        char hot[64], ld[64];
        snprintf(hot, sizeof hot, "%s", key_display_name(g_options.keys[KB_HOTBAR_1 + n].code));
        snprintf(ld, sizeof ld, "%s", key_display_name(g_options.keys[KB_LOAD_TOOLBAR].code));
        hud_set_overlay_message(g, i18n_fmt("inventory.hotbarSaved", ld, hot), 0);
        creative_settings_write(g);
    }
}

static void creative_set_tab(ContainerScreen *cs, Game *g, int tab) {
    CreativeExt *x = cs->ext;
    Player *p = g->player;
    g_selected_tab = tab;           /* Forge's setCurrentCreativeTab leaves tabPage alone: search and inventory are on
                                     * every page, and the other tabs can only be clicked on their own */
    cs->split_count = 0;
    creative_clear_items(x);
    if (tab == TAB_HOTBAR) {
        /* each saved hotbar as a row, or for an empty one the paper that says how to save it */
        for (int i = 0; i < 9; i++) {
            if (!hotbar_snapshot_empty(i)) {
                for (int j = 0; j < 9; j++) creative_push(x, stack_copy(&g_hotbars[i][j]));
                continue;
            }
            for (int j = 0; j < 9; j++) {
                if (j != i) { creative_push(x, stack_make(0, 0, 0)); continue; }
                ItemStack st = stack_make(339, 1, 0);
                st.tag = nbt_new(TAG_COMPOUND, "tag");
                nbt_add(st.tag, nbt_new(TAG_COMPOUND, "CustomCreativeLock"));
                Nbt *disp = nbt_add(st.tag, nbt_new(TAG_COMPOUND, "display"));
                char a[64], b[64];
                snprintf(a, sizeof a, "%s", key_display_name(g_options.keys[KB_SAVE_TOOLBAR].code));
                snprintf(b, sizeof b, "%s", key_display_name(g_options.keys[KB_HOTBAR_1 + i].code));
                nbt_set_string(disp, "Name", i18n_fmt("inventory.hotbarInfo", a, b));
                creative_push(x, st);
            }
        }
    } else if (tab != TAB_SEARCH) {
        const ModCreative *mc = mod_creative();
        if (tab < 12) {
            CreativeMore more = {x, NULL};
            const CreativeEntry *prev = NULL;
            for (int i = 0; i < N_CREATIVE; i++) {
                const CreativeEntry *e = &CREATIVE_ITEMS[i];
                if (!(e->tabs & TB(tab)) || !item_by_id(e->id)) continue;
                if (prev) mods_reg_creative_between(tab, prev->id, prev->arg, e->id, e->arg, creative_more, &more);
                prev = e;
                creative_push(x, creative_make_stack(e));
            }
            if (prev) mods_reg_creative_between(tab, prev->id, prev->arg, -1, NULL, creative_more, &more);
        }
        /* Mod items come after vanilla's on a shared tab - a mod adds to the end of a tab, it does not shuffle
         * what was there - and are the whole of a tab the mod owns. */
        for (int i = 0; i < mc->item_count; i++)
            if (mc->items[i].tab == tab && item_by_id(mc->items[i].item_id))
                creative_push(x, mod_entry_stack(&mc->items[i]));
    }
    /* rebuild the slot list */
    container_init(&cs->c, g);
    x->destroy_slot = -1;
    if (tab == TAB_INVENTORY) {
        g_player_craft.w = g_player_craft.h = 2;
        build_player_container(&cs->c, p, &g_player_craft);
        for (int i = 0; i < cs->c.count; i++) {
            CSlot *s = &cs->c.slots[i];
            if (i >= 5 && i < 9) {
                int k = i - 5;
                s->x = 54 + k / 2 * 54;
                s->y = 6 + k % 2 * 27;
            } else if (i < 5) {
                s->x = s->y = -2000;
            } else if (i == 45) {
                s->x = 35;
                s->y = 20;
            } else {
                int k = i - 9;
                s->x = 9 + k % 9 * 18;
                s->y = i >= 36 ? 112 : 54 + k / 9 * 18;
            }
        }
        x->destroy_slot = container_add(&cs->c, &g_basic_inv[0], INV_CREATIVE, 0, 173, 112, SK_NORMAL);
    } else {
        for (int r = 0; r < 5; r++)
            for (int i = 0; i < 9; i++) container_add(&cs->c, &g_basic_inv[r * 9 + i], INV_CREATIVE, r * 9 + i, 9 + i * 18, 18 + r * 18, SK_LOCKED);
        for (int i = 0; i < 9; i++) container_add(&cs->c, &p->main[i], INV_PLAYER, i, 9 + i * 18, 112, SK_NORMAL);
        cs->c.transfer = creative_transfer;
    }
    cs->c.can_merge_slot = creative_can_merge;
    cs->c.can_drag_into = creative_can_drag;
    x->search_visible = tab == TAB_SEARCH;
    if (tab == TAB_SEARCH) {
        x->search.focused = 1;
        textfield_set(&x->search, "");
        creative_update_search(x);
    } else {
        x->search.focused = 0;
    }
    x->scroll = 0.0f;
    creative_scroll_to(x, 0.0f);
}

static void creative_handle_click(ContainerScreen *cs, Game *g, int n, int n2, int type) {
    CreativeExt *x = cs->ext;
    Player *p = g->player;
    ItemStack *cursor = &p->cursor;
    x->clear_search = 1;
    int quick = type == CT_QUICK_MOVE;
    if (n == -999 && type == CT_PICKUP) type = CT_THROW;
    int slot = n >= 0 && n < cs->c.count ? n : -1;
    if (slot >= 0 || g_selected_tab == TAB_INVENTORY || type == CT_QUICK_CRAFT) {
        if (slot >= 0 && !slot_can_take(&cs->c, slot)) return;
        if (slot >= 0 && slot == x->destroy_slot && quick) {
            ItemStack none = stack_make(0, 0, 0);
            for (int i = 0; i < 46; i++) creative_send_slot(g, &none, i);
            for (int i = 0; i < INV_MAIN; i++) { stack_free(&p->main[i]); memset(&p->main[i], 0, sizeof p->main[i]); }
            for (int i = 0; i < INV_ARMOR; i++) { stack_free(&p->armor[i]); memset(&p->armor[i], 0, sizeof p->armor[i]); }
            stack_free(&p->offhand); memset(&p->offhand, 0, sizeof p->offhand);
            for (int i = 0; i < 4; i++) { stack_free(&g_player_craft.grid[i]); memset(&g_player_craft.grid[i], 0, sizeof(ItemStack)); }
            stack_free(&g_player_craft.result);   /* slot 0 went out empty with the rest */
            memset(&g_player_craft.result, 0, sizeof g_player_craft.result);
        } else if (g_selected_tab == TAB_INVENTORY) {
            if (slot >= 0 && slot == x->destroy_slot) {
                stack_free(cursor);
                memset(cursor, 0, sizeof *cursor);
            } else if (type == CT_THROW && slot >= 0 && !stack_empty(cs->c.slots[slot].st)) {
                ItemStack t = slot_decr(&cs->c, slot, n2 == 0 ? 1 : stack_max_size(cs->c.slots[slot].st));
                creative_send_drop(g, &t);
                creative_send_slot(g, cs->c.slots[slot].st, slot);
                player_toss_stack(p, t, 1);
            } else if (type == CT_THROW && !stack_empty(cursor)) {
                ItemStack t = *cursor;
                memset(cursor, 0, sizeof *cursor);
                creative_send_drop(g, &t);
                player_toss_stack(p, t, 1);
            } else {
                ItemStack r = container_slot_click(&cs->c, slot >= 0 ? slot : n, n2, type);
                stack_free(&r);
                creative_detect_and_send(g);
            }
        } else if (type != CT_QUICK_CRAFT && slot >= 0 && cs->c.slots[slot].inv == INV_CREATIVE) {
            ItemStack *s3 = cs->c.slots[slot].st;
            if (type == CT_SWAP) {
                if (!stack_empty(s3) && n2 >= 0 && n2 < 9) {
                    ItemStack t = stack_copy(s3);
                    t.count = stack_max_size(&t);
                    st_set(&p->main[n2], t);
                    creative_detect_and_send(g);
                }
                return;
            }
            if (type == CT_CLONE) {
                if (stack_empty(cursor) && !stack_empty(s3)) {
                    ItemStack t = stack_copy(s3);
                    t.count = stack_max_size(&t);
                    st_set(cursor, t);
                }
                return;
            }
            if (type == CT_THROW) {
                if (!stack_empty(s3)) {
                    ItemStack t = stack_copy(s3);
                    t.count = n2 == 0 ? 1 : stack_max_size(&t);
                    creative_send_drop(g, &t);
                    player_toss_stack(p, t, 1);
                }
                return;
            }
            if (!stack_empty(cursor) && !stack_empty(s3) && st_item_equal(cursor, s3) && stack_tags_equal(cursor, s3)) {
                if (n2 == 0) {
                    if (quick) cursor->count = stack_max_size(cursor);
                    else if (cursor->count < stack_max_size(cursor)) cursor->count++;
                } else {
                    cursor->count--;
                    st_normalize(cursor);
                }
            } else if (stack_empty(s3) || !stack_empty(cursor)) {
                if (n2 == 0) {
                    stack_free(cursor);
                    memset(cursor, 0, sizeof *cursor);
                } else {
                    cursor->count--;
                    st_normalize(cursor);
                }
            } else {
                st_set(cursor, stack_copy(s3));
                if (quick) cursor->count = stack_max_size(cursor);
            }
        } else {
            /* hotbar slots / quick craft (ContainerCreative: 45 creative slots, then the hotbar at 45..53). The
             * container click's own drop of a thrown item spawns nothing on the client (player_toss_stack); the
             * server is told with the slot packets below, and a THROW whose slot still holds items also sends the
             * creative drop (vanilla reads the clicked stack after the click, so throwing the last item of a stack
             * sends no drop). A drag is applied by its end event alone (Container.getDragEvent(n2) == 2, which is
             * n2 & 3 - the drag mode is bits 2..3), and that event, on no slot, sends the whole hotbar: the add
             * events before it only send their slots' old contents. */
            ItemStack r = container_slot_click(&cs->c, slot >= 0 ? slot : n, n2, type);
            stack_free(&r);
            int size = cs->c.count;
            if ((n2 & 3) == 2) {                                   /* Container.getDragEvent(n2) == 2, as the drag end is */
                for (int i = 0; i < 9 && 45 + i < size; i++) creative_send_slot(g, cs->c.slots[45 + i].st, 36 + i);
            } else if (slot >= 0) {
                creative_send_slot(g, cs->c.slots[slot].st, slot - size + 9 + 36);
                if (type == CT_SWAP && n2 >= 0 && n2 < 9) {
                    creative_send_slot(g, &p->main[n2], 45 + n2 - size + 9 + 36);
                } else if (type == CT_THROW && !stack_empty(cs->c.slots[slot].st)) {
                    ItemStack t = stack_copy(cs->c.slots[slot].st);
                    t.count = n2 == 0 ? 1 : stack_max_size(&t);
                    creative_send_drop(g, &t);
                    stack_free(&t);
                }
                creative_detect_and_send(g);
            }
        }
    } else if (!stack_empty(cursor)) {
        if (n2 == 0) {
            ItemStack t = *cursor;
            memset(cursor, 0, sizeof *cursor);
            creative_send_drop(g, &t);
            player_toss_stack(p, t, 1);
        }
        if (n2 == 1) {
            ItemStack t = st_split(cursor, 1);
            creative_send_drop(g, &t);
            player_toss_stack(p, t, 1);
        }
    }
}

static void creative_tab_rect(ContainerScreen *cs, int tab, int *ox, int *oy) {
    int col = tab_column(tab);
    int x = 28 * col;
    if (tab_right(tab)) x = cs->xsize - 28 * (6 - col) + 2;
    else if (col > 0) x += col;
    *ox = x;
    *oy = tab_top_row(tab) ? -32 : cs->ysize;
}

static int creative_mouse_over_tab(ContainerScreen *cs, int tab, int rx, int ry) {
    int x, y;
    creative_tab_rect(cs, tab, &x, &y);
    return rx >= x && rx <= x + 28 && ry >= y && ry <= y + 32;
}

static void creative_draw_tab(ContainerScreen *cs, int tab) {
    int selected = tab == g_selected_tab, top = tab_top_row(tab), col = tab_column(tab);
    int u = col * 28, v = 0;
    int x = cs->left + 28 * col, y = cs->top;
    if (selected) v += 32;
    if (tab_right(tab)) x = cs->left + cs->xsize - 28 * (6 - col);
    else if (col > 0) x += col;
    if (top) y -= 28;
    else { v += 64; y += cs->ysize - 4; }
    tex_bind("textures/gui/container/creative_inventory/tabs.png");
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gui_draw_tex(x, y, u, v, 28, 32);
    glDisable(GL_BLEND);
    ItemStack icon = tab_icon_stack(tab);
    x += 6;
    y += 8 + (top ? 1 : -1);
    gui_draw_item(&icon, x, y);
    gui_draw_item_overlay(&icon, x, y);
    glDisable(GL_DEPTH_TEST);
}

static void creative_draw_bg(ContainerScreen *cs, Game *g, int mx, int my, float partial) {
    (void)partial;
    CreativeExt *x = cs->ext;
    int tabs[16], nt = page_tabs(tabs, 16);
    for (int i = 0; i < nt; i++) if (tabs[i] != g_selected_tab) creative_draw_tab(cs, tabs[i]);
    tex_bind(tab_background(g_selected_tab));
    glColor4f(1, 1, 1, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gui_draw_tex(cs->left, cs->top, 0, 0, cs->xsize, cs->ysize);
    glDisable(GL_BLEND);
    if (x->search_visible) {
        x->search.x = cs->left + 82;
        x->search.y = cs->top + 6;
        textfield_draw(&x->search);
    }
    int sx = cs->left + 175, sy = cs->top + 18, sy2 = sy + 112;
    tex_bind("textures/gui/container/creative_inventory/tabs.png");
    glColor4f(1, 1, 1, 1);
    if (tab_has_scrollbar(g_selected_tab))
        gui_draw_tex(sx, sy + (int)((float)(sy2 - sy - 17) * x->scroll), 232 + (creative_needs_scrollbars(x) ? 0 : 12), 0, 12, 15);
    /* Forge's drawGuiContainerBackgroundLayer stops here when the selected tab is on another page (search and
     * inventory excepted, which every page shows): drawn anyway, it lands on the slot the page's own tab has there,
     * highlighted and with the other page's icon, over a tab that is not the one whose items are showing */
    if (tab_page(g_selected_tab) != g_tab_page && g_selected_tab != TAB_SEARCH && g_selected_tab != TAB_INVENTORY) return;
    creative_draw_tab(cs, g_selected_tab);
    /* GuiContainerCreative.drawGuiContainerBackgroundLayer: the inventory tab ends with
     * GuiInventory.drawEntityOnScreen(guiLeft + 88, guiTop + 45, 20, guiLeft + 88 - mouseX, guiTop + 45 - 30 - mouseY) */
    if (g_selected_tab == TAB_INVENTORY)
        render_player_inventory_preview(g->player, cs->left + 88, cs->top + 45, 20,
                                        (float)(cs->left + 88 - mx), (float)(cs->top + 45 - 30 - my));
}

static void creative_draw_fg(ContainerScreen *cs, Game *g, int mx, int my) {
    (void)cs; (void)g; (void)mx; (void)my;
    if (tab_has_title(g_selected_tab)) {
        char key[96];
        tab_label_key(g_selected_tab, key, sizeof key);
        cs_draw_label(i18n(key), 8, 6);
    }
}

/* The page arrows, above the tab strip, and only when there is more than one page - so in a game with no mods
 * nothing new is ever drawn or clickable. [forgegui2] Forge's initGui: "if (tabCount > 12) { buttonList.add(new
 * GuiButton(101, guiLeft, guiTop - 50, 20, 20, "<")); buttonList.add(new GuiButton(102, guiLeft + xSize - 20, ...,
 * ">")); }" - in the screen's buttonList, never disabled (actionPerformed clamps the page). */
static void creative_layout_pages(ContainerScreen *cs) {
    CreativeExt *x = cs->ext;
    memset(&x->prev_page, 0, sizeof x->prev_page);
    memset(&x->next_page, 0, sizeof x->next_page);
    if (creative_pages() <= 1) return;
    button_init(&x->prev_page, 101, cs->left, cs->top - 50, 20, 20, "<");
    button_init(&x->next_page, 102, cs->left + cs->xsize - 20, cs->top - 50, 20, 20, ">");
    screen_button_ref(&x->prev_page);
    screen_button_ref(&x->next_page);
}

static void creative_draw(Screen *s, Game *g, int mx, int my, float partial) {
    ContainerScreen *cs = s->data;
    CreativeExt *x = cs->ext;
    gui_draw_default_background(g);
    int down = plat_mouse_down(0);
    int sx = cs->left + 175, sy = cs->top + 18, sx2 = sx + 14, sy2 = sy + 112;
    if (!x->was_clicking && down && mx >= sx && my >= sy && mx < sx2 && my < sy2) x->scrolling = creative_needs_scrollbars(x);
    if (!down) x->scrolling = 0;
    x->was_clicking = down;
    if (x->scrolling) {
        x->scroll = clampf(((float)(my - sy) - 7.5f) / ((float)(sy2 - sy) - 15.0f), 0.0f, 1.0f);
        creative_scroll_to(x, x->scroll);
    }
    cs_draw_container(cs, g, mx, my, partial);
    if (x->has_effects) draw_effect_panels(g, cs->left, cs->top);
    if (creative_pages() > 1) {   /* "if (maxPages != 0)" */
        char page[32];
        button_draw(&x->prev_page, mx, my);
        button_draw(&x->next_page, mx, my);
        snprintf(page, sizeof page, "%d / %d", g_tab_page + 1, creative_pages());
        font_draw_centered(page, cs->left + cs->xsize / 2, cs->top - 44, 0xFFFFFF);
    }
    {
        int tabs[16], nt = page_tabs(tabs, 16);
        for (int i = 0; i < nt; i++) {
            int tx, ty;
            creative_tab_rect(cs, tabs[i], &tx, &ty);
            if (cs_point_in_region(cs, tx + 3, ty + 3, 23, 27, mx, my)) {
                char key[96];
                const char *line;
                tab_label_key(tabs[i], key, sizeof key);
                line = i18n(key);
                gui_draw_tooltip(g, &line, 1, mx, my);
                break;
            }
        }
    }
    if (x->destroy_slot >= 0 && g_selected_tab == TAB_INVENTORY &&
        cs_point_in_region(cs, cs->c.slots[x->destroy_slot].x, cs->c.slots[x->destroy_slot].y, 16, 16, mx, my)) {
        const char *line = i18n("inventory.binSlot");
        gui_draw_tooltip(g, &line, 1, mx, my);
    }
    glColor4f(1, 1, 1, 1);
    cs_render_hovered_tooltip(cs, g, mx, my);
}

/* GuiContainerCreative.actionPerformed (Forge): the page buttons, by id ([forgegui3] a mod's button of theirs too) */
static void creative_action(Screen *s, Game *g, Button *act) {
    if (act->id == 101) g_tab_page = g_tab_page - 1 > 0 ? g_tab_page - 1 : 0;
    else if (act->id == 102) g_tab_page = g_tab_page + 1 < creative_pages() - 1 ? g_tab_page + 1 : creative_pages() - 1;
}

static void creative_mouse_down(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    CreativeExt *x = cs->ext;
    if (button == 0) {
        int tabs[16], nt = page_tabs(tabs, 16);
        /* GuiContainerCreative.mouseClicked: a press on a tab returns before super.mouseClicked (the tab is chosen on
         * the release) - [forgegui4] no button of the list is pressed, the mods' neither */
        for (int i = 0; i < nt; i++)
            if (creative_mouse_over_tab(cs, tabs[i], mx - cs->left, my - cs->top)) { screen_press_consumed(); return; }
        /* the page buttons ([forgegui2] ActionPerformedEvent.Pre, cancelled: the loop ends), then [forgegui3] the mods'
         * (game.c screen_buttons_click: [forgegui4] each the press is on); one on a page button ends the press */
        Button *pages[2] = {&x->prev_page, &x->next_page};
        /* [forgegui5] then GuiContainer's slot code (cs_mouse_down), a page button pressed or not */
        if (screen_buttons_click(pages, 2, mx, my, creative_action) == 2) return;
    }
    cs_mouse_down(s, g, mx, my, button);
}

static void creative_mouse_up(Screen *s, Game *g, int mx, int my, int button) {
    ContainerScreen *cs = s->data;
    if (button == 0) {
        int tabs[16], nt = page_tabs(tabs, 16);
        for (int i = 0; i < nt; i++) {
            if (!creative_mouse_over_tab(cs, tabs[i], mx - cs->left, my - cs->top)) continue;
            if (cs->event_button == button) cs->event_button = -1;
            creative_set_tab(cs, g, tabs[i]);
            return;
        }
    }
    cs_mouse_up(s, g, mx, my, button);
}

static void creative_key(Screen *s, Game *g, int key, uint32_t chr) {
    ContainerScreen *cs = s->data;
    CreativeExt *x = cs->ext;
    if (!g->player) return;
    if (!key) {
        /* text input */
        if (x->swallow_char) { x->swallow_char = 0; return; }
        if (g_selected_tab != TAB_SEARCH) return;
        if (x->clear_search) { x->clear_search = 0; textfield_set(&x->search, ""); }
        if (textfield_key(&x->search, 0, chr)) creative_update_search(x);
        return;
    }
    x->swallow_char = 0;
    if (g_selected_tab != TAB_SEARCH) {
        if (key == g_options.keys[KB_CHAT].code) {
            creative_set_tab(cs, g, TAB_SEARCH);
            x->swallow_char = 1;
        } else {
            cs_key(s, g, key, 0);
        }
        return;
    }
    if (x->clear_search) { x->clear_search = 0; textfield_set(&x->search, ""); }
    if (check_hotbar_keys(cs, g, key)) { x->swallow_char = 1; return; }
    if (textfield_key(&x->search, key, 0)) {
        creative_update_search(x);
        if (key == KEY_V) x->swallow_char = 1;
        return;
    }
    if (key == KEY_ESCAPE) cs_key(s, g, key, 0);
}

static void creative_wheel(Screen *s, Game *g, int delta) {
    (void)g;
    ContainerScreen *cs = s->data;
    CreativeExt *x = cs->ext;
    if (delta == 0 || !creative_needs_scrollbars(x)) return;
    int rows = (x->item_count + 9 - 1) / 9 - 5;
    int d = delta > 0 ? 1 : -1;
    x->scroll = clampf((float)((double)x->scroll - (double)d / (double)rows), 0.0f, 1.0f);
    creative_scroll_to(x, x->scroll);
}

static int creative_tick(ContainerScreen *cs, Game *g) {
    CreativeExt *x = cs->ext;
    textfield_tick(&x->search);
    if (!g->player->is_creative) {
        game_display_screen(g, screen_survival_inventory());
        return 1;
    }
    return 0;
}

static void creative_close(ContainerScreen *cs, Game *g) {
    CreativeExt *x = cs->ext;
    creative_clear_items(x);
    free(x->items);
    x->items = NULL;
    for (int i = 0; i < 45; i++) stack_free(&g_basic_inv[i]);
    memset(g_basic_inv, 0, sizeof g_basic_inv);
    /* the survival 2x2 grid is only reachable in the inventory tab (hidden slots); closed like GuiInventory's */
    player_craft_closed(g);
}

static void creative_layout(ContainerScreen *cs, Game *g) {
    CreativeExt *x = cs->ext;
    int keep_tab = g_selected_tab;
    /* InventoryEffectRenderer.updateActivePotionEffects: shift the window right to make room for the effect list */
    GuiEffect eff[1];
    x->has_effects = gui_player_effects(g, eff, 1) > 0;
    if (x->has_effects) cs->left = 160 + (g->scaled_width - cs->xsize - 200) / 2;
    textfield_init(&x->search, cs->left + 82, cs->top + 6, 80, FONT_HEIGHT, 50);
    x->search.bordered = 0;
    creative_set_tab(cs, g, keep_tab);
    creative_detect_and_send(g);   /* inventoryContainer.addListener(CreativeCrafting) runs detectAndSendChanges */
    creative_layout_pages(cs);
}

static void creative_init(Screen *s, Game *g) {
    if (!g->player || !g->player->is_creative) return;
    cs_init(s, g);
}

static const ScreenClass CREATIVE_SCREEN_CLASS = {
    "GuiContainerCreative", creative_init, creative_draw, cs_tick, creative_key, creative_mouse_down, creative_mouse_up,
    cs_mouse_drag, creative_wheel, cs_close, 0, cs_closed};

Screen *screen_creative_inventory(void) {
    ContainerScreen *cs = container_screen_alloc(-2);
    CreativeExt *x = xcalloc(1, sizeof *x);
    x->destroy_slot = -1;
    cs->ext = x;
    cs->xsize = 195;
    cs->ysize = 136;
    cs->draw_bg = creative_draw_bg;
    cs->draw_fg = creative_draw_fg;
    cs->handle_click = creative_handle_click;
    cs->on_tick = creative_tick;
    cs->on_close = creative_close;
    cs->layout = creative_layout;
    return screen_new(&CREATIVE_SCREEN_CLASS, cs);
}
