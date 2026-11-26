/* container.c - net.minecraft.inventory, shared by the server's windows and the client's screens (container.h):
 * Container.slotClick (all seven ClickTypes, the QUICK_CRAFT drag state machine, the shift-click merge, the hotbar
 * swap, the throw, the double-click pickup-all), the Slot subclasses' rules, InventoryCrafting / SlotCrafting,
 * ContainerPlayer, the transferStackInSlot of every vanilla container, InventoryMerchant's recipe matching and the
 * InventoryEnderChest. */
#include "container.h"
#include "mods_reg.h"       /* the Lua mods' brewing inputs */
#include "mods.h"           /* ItemTossEvent, a mod item's armour slot */
#include "advancements.h"   /* statistics, recipe unlocks, BREWED_POTION */
#include "maps.h"           /* [items] ItemMap.onCreated */
#include "entity.h"
#include <stdlib.h>
#include <string.h>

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

int st_equal(const ItemStack *a, const ItemStack *b) {
    int ae = stack_empty(a), be = stack_empty(b);
    if (ae || be) return ae && be;
    return a->id == b->id && a->count == b->count && a->damage == b->damage && stack_tags_equal(a, b);
}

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
        /* SlotCrafting.decrStackSize: amountCrafted += min(amount, count) - what stat.craftItem counts, however much
         * the inventory then hands over (a right-click's half, a Q's one: the whole stack goes either way) */
        if (!stack_empty(s->st)) c->removed += n < s->st->count ? n : s->st->count;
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

int container_can_merge_slot(Container *c, int i) { return c->can_merge_slot ? c->can_merge_slot(c, i) : 1; }
int container_can_drag_into(Container *c, int i) { return c->can_drag_into ? c->can_drag_into(c, i) : 1; }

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
                (c->drag_mode == 2 || cursor->count > c->drag_count) && container_can_drag_into(c, n) && !drag_contains(c, n))
                c->drag_slots[c->drag_count++] = n;
        } else if (c->drag_event == 2) {
            if (c->drag_count > 0) {
                ItemStack copy = stack_copy(cursor);
                int remaining = cursor->count;
                for (int k = 0; k < c->drag_count; k++) {
                    int s = c->drag_slots[k];
                    if (!container_can_add_to_slot(c, s, cursor, 1) || !slot_is_valid(c, s, cursor) ||
                        (c->drag_mode != 2 && cursor->count < c->drag_count) || !container_can_drag_into(c, s)) continue;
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
                    if (c->slots[n].kind == SK_CRAFT_RESULT) c->removed += moved.count;   /* SlotCrafting.onSwapCraft */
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
                    if (stack_empty(s14) || !container_can_add_to_slot(c, j, cursor, 1) || !slot_can_take(c, j) || !container_can_merge_slot(c, j)) continue;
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

/* ContainerChest's rule: own slots [0, tile_slots), the player's inventory after them */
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
    /* (the tutorial sees the result in the SPacketSetSlot slotChangedCraftingGrid sends: net_client.c) */
}

void craft_take_grid(Container *c, ItemStack *grid, int w, int h) {
    int n = w * h;
    ItemStack remaining[9];
    crafting_remaining(grid, w, h, remaining);
    Player *p = cplayer(c);
    /* SlotCrafting.onCrafting: stat.craftItem by amountCrafted (zeroed), the recipe unlocked (a server's world only) */
    int crafted = c->removed;
    c->removed = 0;
    adv_on_crafted(p, grid, w, h, crafted);
    for (int i = 0; i < n; i++) {
        ItemStack *g = &grid[i];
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
    c->dirty = 1;
}

void craft_on_take(Container *c, CraftState *cs) {
    craft_take_grid(c, cs->grid, cs->w, cs->h);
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

/* [items] the world the container's player is in belongs to a client (a server's world, single player's
 * included): Container.slotChangedCraftingGrid returns there without computing anything */
static int client_container(Container *c) {
    Player *p = cplayer(c);
    return p && p->e.world && p->e.world->is_remote;
}

static void player_container_changed(Container *c, int i) {
    if (c->slots[i].inv == INV_CRAFT_MATRIX && !client_container(c)) craft_recompute((CraftState *)c->owner);
}

static void player_container_on_take(Container *c, int i, ItemStack *taken) {
    (void)taken;
    if (c->slots[i].kind == SK_CRAFT_RESULT) craft_on_take(c, (CraftState *)c->owner);
}

/* Container.canMergeSlot of a crafting container: the double-click never collects from the result */
int craft_can_merge(Container *c, int i) { return c->slots[i].inv != INV_CRAFT_RESULT; }

ItemStack transfer_player_inventory(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s2 = c->slots[n].st;
    if (stack_empty(s2)) return ret;
    ret = stack_copy(s2);
    int eq = equipment_slot_for(&ret);
    int fail;
    if (n == 0) {
        fail = !container_merge(c, s2, 9, 45, 1);
        /* slot.onSlotChange(moved, old): SlotCrafting.onCrafting(stack, old - new) - the items that went in, not the
         * result's whole count (what did not fit is dropped below, and counts for nothing) */
        if (!fail && ret.count > (stack_empty(s2) ? 0 : s2->count)) c->removed += ret.count - (stack_empty(s2) ? 0 : s2->count);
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
    c->can_merge_slot = craft_can_merge;
}

/* ================================================================== transferStackInSlot per container */
/* the slots before the first of the player's: the block's, the entity's or the mod's own */
int container_own_slots(const Container *c) {
    int n = 0;
    while (n < c->count && c->slots[n].inv != INV_PLAYER) n++;
    return n;
}

ItemStack transfer_chest(Container *c, int n) { return transfer_tile_then_player(c, n, container_own_slots(c), 0); }
ItemStack transfer_dispenser(Container *c, int n) { return transfer_tile_then_player(c, n, 9, 1); }

/* ContainerWorkbench.transferStackInSlot: 0 result, 1..9 grid, 10..36 inventory, 37..45 hotbar. As in
 * ContainerPlayer's, the result slot's onTake crafts again, and what was left of the old result is dropped. */
ItemStack transfer_workbench(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n == 0) {
        /* [items] Item.onCreated before the merge (a map from RecipesMapExtending is scaled) */
        if (c->player) maps_on_crafted(c->player->e.world, s);
        fail = !container_merge(c, s, 10, 46, 1);
        /* slot.onSlotChange: SlotCrafting.onCrafting(stack, the count that moved) (transfer_player_inventory) */
        if (!fail && ret.count > (stack_empty(s) ? 0 : s->count)) c->removed += ret.count - (stack_empty(s) ? 0 : s->count);
    } else if (n >= 10 && n < 37) {
        fail = !container_merge(c, s, 37, 46, 0);
    } else if (n >= 37 && n < 46) {
        fail = !container_merge(c, s, 10, 37, 0);
    } else {
        fail = !container_merge(c, s, 10, 46, 0);
    }
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    slot_changed(c, n);   /* a grid slot: onCraftMatrixChanged */
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    ItemStack rest = stack_copy(s);
    slot_on_take(c, n, s);
    Player *p = cplayer(c);
    if (n == 0 && p) player_toss_stack(p, rest, 0);
    else stack_free(&rest);
    return ret;
}

/* ContainerFurnace.transferStackInSlot: 0 input, 1 fuel, 2 output; 3..29 inventory, 30..38 hotbar. The output's
 * onSlotChange is SlotFurnaceOutput.onCrafting(stack, amount): the items moved count towards the experience, which
 * the container's on_take for slot 2 pays out. */
ItemStack transfer_furnace(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n == 2) {
        fail = !container_merge(c, s, 3, 39, 1);
        int moved = ret.count - (stack_empty(s) ? 0 : s->count);
        if (!fail && moved > 0) {
            c->removed += moved;
            slot_on_take(c, 2, &ret);
        }
    } else if (n == 1 || n == 0) {
        fail = !container_merge(c, s, 3, 39, 0);
    } else {
        ItemStack smelted = furnace_smelting_result(s);
        int smeltable = !stack_empty(&smelted);
        stack_free(&smelted);
        if (smeltable) fail = !container_merge(c, s, 0, 1, 0);
        else if (furnace_is_fuel(s)) fail = !container_merge(c, s, 1, 2, 0);
        else if (n >= 3 && n < 30) fail = !container_merge(c, s, 30, 39, 0);
        else fail = n >= 30 && n < 39 && !container_merge(c, s, 3, 30, 0);
    }
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    c->dirty = 1;
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (n != 2) slot_on_take(c, n, s);
    return ret;
}

/* ContainerBrewingStand.transferStackInSlot: 0..2 potions, 3 ingredient, 4 fuel; 5..31 inventory, 32..40 hotbar.
 * A potion goes up only one at a time (Potion.canHoldPotion and a count of one: a stack of glass bottles does not). */
ItemStack transfer_brewing(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n >= 0 && n <= 4) fail = !container_merge(c, s, 5, 41, 1);
    else if (slot_is_valid(c, 3, s)) fail = !container_merge(c, s, 3, 4, 0);
    else if (slot_is_valid(c, 0, s) && s->count == 1) fail = !container_merge(c, s, 0, 3, 0);
    else if (slot_is_valid(c, 4, s)) fail = !container_merge(c, s, 4, 5, 0);
    else if (n >= 5 && n < 32) fail = !container_merge(c, s, 32, 41, 0);
    else if (n >= 32 && n < 41) fail = !container_merge(c, s, 5, 32, 0);
    else fail = !container_merge(c, s, 5, 41, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    c->dirty = 1;
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    slot_on_take(c, n, s);
    return ret;
}

/* ContainerBrewingStand.Potion.onTake: BREWED_POTION, for the player the container serves */
void brewing_potion_taken(Container *c, int index, ItemStack *taken) {
    Player *p = cplayer(c);
    if (index < 0 || index > 2 || !taken || !taken->tag || !p) return;
    const char *type = nbt_string(taken->tag, "Potion", NULL);
    if (type) adv_trigger_brewed_potion(p, type);
}

/* the tail every container with a putStack(EMPTY) / onSlotChanged split shares (enchanting table, anvil, beacon) */
static ItemStack transfer_done(Container *c, int n, ItemStack *s, ItemStack ret, int ok) {
    if (!ok) { stack_free(&ret); return stack_make(0, 0, 0); }
    if (stack_empty(s)) slot_put(c, n, stack_make(0, 0, 0));
    else slot_changed(c, n);
    if (!stack_empty(s) && s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    slot_on_take(c, n, s);
    return ret;
}

/* ContainerEnchantment.transferStackInSlot: 0 item, 1 lapis, 2..37 player */
ItemStack transfer_enchant(Container *c, int n) {
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return stack_make(0, 0, 0);
    ItemStack ret = stack_copy(s);
    int ok = 1;
    if (n == 0 || n == 1) {
        ok = container_merge(c, s, 2, 38, 1);
    } else if (s->id == 351 && s->damage == 4) {           /* Items.DYE, EnumDyeColor.BLUE */
        ok = container_merge(c, s, 1, 2, 1);
    } else if (stack_empty(c->slots[0].st) && slot_is_valid(c, 0, s)) {
        if (s->tag && s->count == 1) {
            slot_put(c, 0, stack_copy(s));
            s->count = 0;
        } else {
            slot_put(c, 0, stack_make(s->id, 1, s->damage));
            s->count--;
        }
    } else {
        ok = 0;
    }
    return transfer_done(c, n, s, ret, ok);
}

/* ContainerRepair.transferStackInSlot: 0 left, 1 right, 2 output, 3..38 player */
ItemStack transfer_anvil(Container *c, int n) {
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return stack_make(0, 0, 0);
    ItemStack ret = stack_copy(s);
    int ok = 1;
    if (n == 2) ok = container_merge(c, s, 3, 39, 1);
    else if (n == 0 || n == 1) ok = container_merge(c, s, 3, 39, 0);
    else if (n >= 3 && n < 39) ok = container_merge(c, s, 0, 2, 0);
    return transfer_done(c, n, s, ret, ok);
}

/* ContainerBeacon.transferStackInSlot: 0 payment, 1..36 player */
ItemStack transfer_beacon(Container *c, int n) {
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return stack_make(0, 0, 0);
    ItemStack ret = stack_copy(s);
    int ok;
    if (n == 0) ok = container_merge(c, s, 1, 37, 1);
    else if (stack_empty(c->slots[0].st) && slot_is_valid(c, 0, s) && s->count == 1) ok = container_merge(c, s, 0, 1, 0);
    else if (n >= 1 && n < 28) ok = container_merge(c, s, 28, 37, 0);
    else if (n >= 28 && n < 37) ok = container_merge(c, s, 1, 28, 0);
    else ok = container_merge(c, s, 1, 37, 0);
    return transfer_done(c, n, s, ret, ok);
}

/* ContainerMerchant.transferStackInSlot: 0, 1 payment, 2 result, 3..38 player */
ItemStack transfer_merchant(Container *c, int n) {
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n == 2) fail = !container_merge(c, s, 3, 39, 1);
    else if (n == 0 || n == 1) fail = !container_merge(c, s, 3, 39, 0);
    else if (n >= 3 && n < 30) fail = !container_merge(c, s, 30, 39, 0);
    else fail = n >= 30 && n < 39 && !container_merge(c, s, 3, 30, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    slot_changed(c, n);
    if (s->count == ret.count) { stack_free(&ret); return stack_make(0, 0, 0); }
    slot_on_take(c, n, s);
    return ret;
}

/* ContainerHorseInventory.transferStackInSlot: the horse's slots (saddle, armour, chest columns), then the player's */
ItemStack transfer_horse(Container *c, int n) {
    int size = container_own_slots(c);
    ItemStack ret = stack_make(0, 0, 0);
    ItemStack *s = c->slots[n].st;
    if (stack_empty(s)) return ret;
    ret = stack_copy(s);
    int fail;
    if (n < size) fail = !container_merge(c, s, size, c->count, 1);
    else if (slot_is_valid(c, 1, s) && stack_empty(c->slots[1].st)) fail = !container_merge(c, s, 1, 2, 0);
    else if (slot_is_valid(c, 0, s)) fail = !container_merge(c, s, 0, 1, 0);
    else fail = size <= 2 || !container_merge(c, s, 2, size, 0);
    if (fail) { stack_free(&ret); return stack_make(0, 0, 0); }
    st_normalize(s);
    slot_changed(c, n);
    return ret;
}

/* ================================================================== ContainerHorseInventory's slots */
/* the saddle slot takes one saddle when the horse can wear one; the armour slot horse armour, or a llama's carpet */
int horse_slot_valid(int flags, Container *c, int i, const ItemStack *st) {
    const CSlot *s = &c->slots[i];
    if (s->inv == INV_PLAYER) return 1;
    if (s->index == 0) return !stack_empty(st) && st->id == 329 && stack_empty(s->st) && (flags & HF_SADDLE);
    if (s->index == 1) {
        if (stack_empty(st) || !(flags & HF_ARMOR)) return 0;
        return (flags & HF_LLAMA) ? st->id == 171 : st->id >= 417 && st->id <= 419;   /* carpet / HorseArmorType */
    }
    return 1;
}

int horse_slot_limit(Container *c, int i) { return c->slots[i].inv != INV_PLAYER && c->slots[i].index == 1 ? 1 : 64; }

/* ================================================================== InventoryMerchant */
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

int merchant_stacks_exactly_equal(const ItemStack *in, const ItemStack *recipe) {
    int ein = stack_empty(in), er = stack_empty(recipe);
    if (ein || er) return ein && er;
    if (in->id != recipe->id || in->damage != recipe->damage) return 0;
    return !recipe->tag || (in->tag && nbt_contained(recipe->tag, in->tag));
}

int merchant_recipe_fits(const ItemStack *buy1, const ItemStack *buy2, const ItemStack *a, const ItemStack *b) {
    if (!merchant_stacks_exactly_equal(a, buy1) || a->count < buy1->count) return 0;
    if (stack_empty(buy2)) return stack_empty(b);
    return merchant_stacks_exactly_equal(b, buy2) && b->count >= buy2->count;
}

int merchant_can_recipe_be_used(MerchantRecipe *list, int count, const ItemStack *a, const ItemStack *b, int n) {
    if (n > 0 && n < count) return merchant_recipe_fits(&list[n].buy1, &list[n].buy2, a, b) ? n : -1;
    for (int i = 0; i < count; i++)
        if (merchant_recipe_fits(&list[i].buy1, &list[i].buy2, a, b)) return i;
    return -1;
}

int merchant_do_trade(const ItemStack *buy1, const ItemStack *buy2, ItemStack *a, ItemStack *b) {
    if (stack_empty(a) || a->id != buy1->id || a->count < buy1->count) return 0;
    if (!stack_empty(buy2) && !stack_empty(b) && buy2->id == b->id && b->count >= buy2->count) {
        a->count -= buy1->count;
        b->count -= buy2->count;
        st_normalize(a);
        st_normalize(b);
        return 1;
    }
    if (stack_empty(buy2) && stack_empty(b)) {
        a->count -= buy1->count;
        st_normalize(a);
        return 1;
    }
    return 0;
}

/* ================================================================== InventoryEnderChest */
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
