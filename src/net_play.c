/* net_play.c - serverbound play packets (PlayerControllerMP, EntityPlayerSP, GameSettings.sendSettingsToServer,
 * GuiEditSign, GuiContainer / GuiContainerCreative, GuiGameOver). All functions are no-ops unless connected. */
#include "net.h"
#include "options.h"
#include <string.h>

static int can_send(void) { return g_net.state == NET_PLAY && !g_net.conn.closed; }

static void send_pkt(int id, Buf *b) {
    if (can_send()) net_conn_send(&g_net.conn, id, b->data, b->len);
    buf_free(b);
}

void net_send_client_settings(void) {
    Buf b = {0};
    pw_string(&b, g_options.lang[0] ? g_options.lang : "en_us");
    pw_u8(&b, g_options.render_distance > 0 ? g_options.render_distance : 8);
    pw_varint(&b, g_options.chat_visibility);        /* EnumChatVisibility: 0 full, 1 system, 2 hidden */
    pw_bool(&b, g_options.chat_colors);
    /* GameSettings.sendSettingsToServer: the mask of the EnumPlayerModelParts shown (getPartMask = 1 << partId) [fgmisc] */
    int parts = 0;
    for (int i = 0; i < 7; i++) if (g_options.model_parts[i]) parts |= 1 << i;
    pw_u8(&b, parts);
    pw_varint(&b, g_options.main_hand_right ? 1 : 0); /* EnumHandSide: 0 left, 1 right */
    send_pkt(CP_CLIENT_SETTINGS, &b);
}

/* PlayerControllerMP.syncCurrentPlayItem: CPacketHeldItemChange when the selected hotbar slot changed. Called once
 * per tick (updateController) and before the packets whose vanilla senders call it first. */
void net_sync_held_item(void) {
    Game *g = g_net.game;
    if (!can_send() || !g || !g->player) return;
    if (g->player->current_item != g_net.last_held_slot) net_send_held_item(g->player->current_item);
}

void net_send_dig(int status, int x, int y, int z, int face) {
    if (status == DIG_RELEASE_USE_ITEM) net_sync_held_item();   /* onStoppedUsingItem */
    Buf b = {0};
    pw_varint(&b, status);
    pw_position(&b, x, y, z);
    pw_u8(&b, face);
    send_pkt(CP_PLAYER_DIGGING, &b);
}

void net_send_use_item_on_block(int x, int y, int z, int face, int hand, float hx, float hy, float hz) {
    net_sync_held_item();                                          /* processRightClickBlock */
    Buf b = {0};
    pw_position(&b, x, y, z);
    pw_varint(&b, face);
    pw_varint(&b, hand);
    pw_f32(&b, hx);
    pw_f32(&b, hy);
    pw_f32(&b, hz);
    send_pkt(CP_TRY_USE_ITEM_ON_BLOCK, &b);
}

void net_send_use_item(int hand) {
    net_sync_held_item();                                          /* processRightClick */
    Buf b = {0};
    pw_varint(&b, hand);
    send_pkt(CP_TRY_USE_ITEM, &b);
}

void net_send_held_item(int slot) {
    Buf b = {0};
    pw_i16(&b, slot);
    send_pkt(CP_HELD_ITEM_CHANGE, &b);
    g_net.last_held_slot = slot;
}

void net_send_swing(int hand) {
    Buf b = {0};
    pw_varint(&b, hand);
    send_pkt(CP_ANIMATION, &b);
}

void net_send_chat(const char *msg) {
    /* CPacketChatMessage: at most 256 characters (the server kicks longer messages) */
    char tmp[1100];
    size_t n = 0;
    int chars = 0;
    for (const unsigned char *p = (const unsigned char *)msg; *p && n < 1024; p++) {
        if ((*p & 0xC0) != 0x80 && ++chars > 256) break;   /* count UTF-8 lead bytes */
        tmp[n++] = (char)*p;
    }
    tmp[n] = 0;
    Buf b = {0};
    pw_string(&b, tmp);
    send_pkt(CP_CHAT, &b);
}

void net_send_entity_action(int action) { net_send_entity_action_aux(action, 0); }

void net_send_entity_action_aux(int action, int aux) {
    Buf b = {0};
    pw_varint(&b, g_net.entity_id);
    pw_varint(&b, action);
    pw_varint(&b, aux);
    send_pkt(CP_ENTITY_ACTION, &b);
    if (action == EA_START_SPRINTING || action == EA_STOP_SPRINTING) g_net.server_sprint = action == EA_START_SPRINTING;
    if (action == EA_START_SNEAKING || action == EA_STOP_SNEAKING) g_net.server_sneak = action == EA_START_SNEAKING;
}

short net_next_action_number(void) { return ++g_net.action_number; }

void net_send_click_window(int window_id, int slot, int button, int mode, int action_number, const ItemStack *clicked) {
    Buf b = {0};
    pw_u8(&b, window_id);
    pw_i16(&b, slot);
    pw_u8(&b, button);
    pw_i16(&b, action_number);
    pw_varint(&b, mode);
    pw_slot(&b, clicked);
    send_pkt(CP_CLICK_WINDOW, &b);
}

void net_send_enchant_item(int window_id, int button) {
    Buf b = {0};
    pw_u8(&b, window_id);
    pw_u8(&b, button);
    send_pkt(CP_ENCHANT_ITEM, &b);
}

void net_send_close_window(int window_id) {
    /* GuiContainer.onGuiClosed sends exactly one CPacketCloseWindow; a server window screen already sent its own
     * (net_gui.c) and the generic window-0 close from gui_inventory.c's cs_close must not follow it. */
    if (window_id == 0 && g_net.close_suppress) { g_net.close_suppress = 0; return; }
    Buf b = {0};
    pw_u8(&b, window_id);
    send_pkt(CP_CLOSE_WINDOW, &b);
    if (window_id != 0 && window_id == g_net.window_id) {
        for (int i = 0; i < NET_MAX_WINDOW_SLOTS; i++) stack_free(&g_net.window_items[i]);
        g_net.window_id = 0;
        g_net.window_item_count = 0;
        g_net.window_type[0] = 0;
    }
}

void net_send_creative_slot(int slot, const ItemStack *stack) {
    Buf b = {0};
    pw_i16(&b, slot);
    pw_slot(&b, stack);
    send_pkt(CP_CREATIVE_INVENTORY_ACTION, &b);
}

void net_send_respawn(void) {
    Buf b = {0};
    pw_varint(&b, 0);   /* PERFORM_RESPAWN */
    send_pkt(CP_CLIENT_STATUS, &b);
    Game *g = g_net.game;
    if (g && g->player) g->player->dead = 0;   /* GuiGameOver closes; the server answers with Respawn */
}

void net_send_update_sign(int x, int y, int z, const char *const lines[4]) {
    Buf b = {0};
    pw_position(&b, x, y, z);
    for (int i = 0; i < 4; i++) pw_string(&b, lines[i] ? lines[i] : "");
    send_pkt(CP_UPDATE_SIGN, &b);
}

void net_send_use_entity(int entity_id, int action, int hand, float hx, float hy, float hz) {
    net_sync_held_item();                                          /* attackEntity / interactWithEntity */
    Buf b = {0};
    pw_varint(&b, entity_id);
    pw_varint(&b, action);
    if (action == 2) { pw_f32(&b, hx); pw_f32(&b, hy); pw_f32(&b, hz); }
    if (action != 1) pw_varint(&b, hand);
    send_pkt(CP_USE_ENTITY, &b);
}

void net_send_player_abilities(int flying) {
    Game *g = g_net.game;
    Player *p = g ? g->player : NULL;
    int flags = 0;
    if (p && p->disable_damage) flags |= 1;
    if (flying) flags |= 2;
    if (p && p->allow_flying) flags |= 4;
    if (p && p->is_creative) flags |= 8;
    Buf b = {0};
    pw_u8(&b, flags);
    pw_f32(&b, p ? p->fly_speed : 0.05f);
    pw_f32(&b, p ? p->walk_speed : 0.1f);
    send_pkt(CP_PLAYER_ABILITIES, &b);
}

void net_send_confirm_transaction(int window_id, int action_number, int accepted) {
    Buf b = {0};
    pw_u8(&b, window_id);
    pw_i16(&b, action_number);
    pw_bool(&b, accepted);
    send_pkt(CP_CONFIRM_TRANSACTION, &b);
}

void net_send_client_status(int action) {
    Buf b = {0};
    pw_varint(&b, action);
    send_pkt(CP_CLIENT_STATUS, &b);
}

void net_send_resource_pack_status(int status) {
    Buf b = {0};
    pw_varint(&b, status);
    send_pkt(CP_RESOURCE_PACK_STATUS, &b);
}

void net_send_steer_boat(int left, int right) {
    Buf b = {0};
    pw_bool(&b, left);
    pw_bool(&b, right);
    send_pkt(CP_STEER_BOAT, &b);
}

void net_send_vehicle_move(double x, double y, double z, float yaw, float pitch) {
    Buf b = {0};
    pw_f64(&b, x); pw_f64(&b, y); pw_f64(&b, z);
    pw_f32(&b, yaw); pw_f32(&b, pitch);
    send_pkt(CP_VEHICLE_MOVE, &b);
}

void net_send_input(float strafe, float forward, int jump, int sneak) {
    Buf b = {0};
    pw_f32(&b, strafe);
    pw_f32(&b, forward);
    pw_u8(&b, (jump ? 1 : 0) | (sneak ? 2 : 0));
    send_pkt(CP_INPUT, &b);
}

void net_send_spectate(const uint8_t uuid[16]) {
    Buf b = {0};
    pw_uuid(&b, uuid);
    send_pkt(CP_SPECTATE, &b);
}

/* ================================================================== custom payloads (CPacketCustomPayload) */
void net_send_custom_payload(const char *channel, const uint8_t *data, size_t len) {
    if (!channel || !channel[0]) return;
    Buf b = {0};
    pw_string(&b, channel);
    if (data && len) pw_bytes(&b, data, len);
    send_pkt(CP_CUSTOM_PAYLOAD, &b);
}

static void payload_slot(const char *channel, const ItemStack *st) {
    Buf d = {0};
    pw_slot(&d, st);
    net_send_custom_payload(channel, d.data, d.len);
    buf_free(&d);
}

void net_send_book_edit(const ItemStack *book) { payload_slot("MC|BEdit", book); }
void net_send_book_sign(const ItemStack *book) { payload_slot("MC|BSign", book); }

void net_send_trade_select(int recipe_index) {
    Buf d = {0};
    pw_i32(&d, recipe_index);
    net_send_custom_payload("MC|TrSel", d.data, d.len);
    buf_free(&d);
}

void net_send_beacon(int primary_effect, int secondary_effect) {
    Buf d = {0};
    pw_i32(&d, primary_effect);
    pw_i32(&d, secondary_effect);
    net_send_custom_payload("MC|Beacon", d.data, d.len);
    buf_free(&d);
}

void net_send_item_name(const char *name) {
    Buf d = {0};
    pw_string(&d, name ? name : "");
    net_send_custom_payload("MC|ItemName", d.data, d.len);
    buf_free(&d);
}

void net_send_pick_item(int slot) {
    Buf d = {0};
    pw_varint(&d, slot);
    net_send_custom_payload("MC|PickItem", d.data, d.len);
    buf_free(&d);
}

/* GuiCommandBlock "Done": CPacketCustomPayload "MC|AutoCmd" = TileEntityCommandBlock fillInInfo (x, y, z as ints),
 * command, trackOutput, TileEntityCommandBlock.Mode name, conditional, automatic */
void net_send_command_block(int x, int y, int z, const char *command, int mode, int track_output, int conditional, int automatic) {
    Buf d = {0};
    pw_i32(&d, x);
    pw_i32(&d, y);
    pw_i32(&d, z);
    pw_string(&d, command ? command : "");
    pw_bool(&d, track_output);
    pw_string(&d, mode == 0 ? "SEQUENCE" : mode == 1 ? "AUTO" : "REDSTONE");
    pw_bool(&d, conditional);
    pw_bool(&d, automatic);
    net_send_custom_payload("MC|AutoCmd", d.data, d.len);
    buf_free(&d);
}

/* GuiEditCommandBlockMinecart "Done": "MC|AdvCmd" = getCommandBlockType (1), entity id, command, trackOutput */
void net_send_command_minecart(int entity_id, const char *command, int track_output) {
    Buf d = {0};
    pw_u8(&d, 1);                      /* minecart form */
    pw_i32(&d, entity_id);
    pw_string(&d, command ? command : "");
    pw_bool(&d, track_output);
    net_send_custom_payload("MC|AdvCmd", d.data, d.len);
    buf_free(&d);
}

/* CPacketTabComplete (GuiChat.sendAutocompleteRequest) */
void net_send_tab_complete(const char *text, int assume_command, int has_pos, int x, int y, int z) {
    Buf b = {0};
    pw_string(&b, text ? text : "");
    pw_bool(&b, assume_command);
    pw_bool(&b, has_pos);
    if (has_pos) pw_position(&b, x, y, z);
    send_pkt(CP_TAB_COMPLETE, &b);
}

/* CPacketSeenAdvancements (GuiScreenAdvancements: a tab was opened / the screen was closed) */
void net_send_seen_advancements(const char *opened_tab) {
    Buf b = {0};
    pw_varint(&b, opened_tab ? 0 : 1);                 /* OPENED_TAB, CLOSED_SCREEN */
    if (opened_tab) pw_string(&b, opened_tab);
    send_pkt(CP_SEEN_ADVANCEMENTS, &b);
}

/* CPacketRecipeInfo: SHOWN (a highlighted recipe was looked at) or SETTINGS (book open / craftable filter) */
void net_send_recipe_shown(int recipe_id) {
    Buf b = {0};
    pw_varint(&b, 0);
    pw_i32(&b, recipe_id);
    send_pkt(CP_RECIPE_INFO, &b);
}

void net_send_recipe_settings(int gui_open, int filtering_craftable) {
    Buf b = {0};
    pw_varint(&b, 1);
    pw_bool(&b, gui_open);
    pw_bool(&b, filtering_craftable);
    send_pkt(CP_RECIPE_INFO, &b);
}

/* CPacketPlaceRecipe (GuiRecipeBook click: the server moves the ingredients and answers with SPacketPlaceGhostRecipe
 * when they are missing). recipe_id is the CraftingManager.REGISTRY id. */
void net_send_place_recipe(int window_id, int recipe_id, int make_all) {
    Buf b = {0};
    pw_u8(&b, window_id);
    pw_varint(&b, recipe_id);
    pw_bool(&b, make_all);
    send_pkt(CP_PLACE_RECIPE, &b);
}
