/* player.h - the local player (EntityPlayer / EntityPlayerSP / PlayerCapabilities / FoodStats /
 * InventoryPlayer / PlayerControllerMP block digging). */
#ifndef SC_PLAYER_H
#define SC_PLAYER_H

#include "entity.h"

#define INV_MAIN 36
#define INV_ARMOR 4

typedef struct {
    float move_strafe, move_forward;
    int jump, sneak;
    int forward_down, back_down, left_down, right_down;
} MovementInput;

typedef struct {
    int food_level;
    float saturation, exhaustion;
    int food_timer;
    int prev_food_level;
} FoodStats;

/* Entity.inPortal / portalCounter / timeUntilPortal plus Entity.setPortal's record of where the player entered
 * (lastPortalPos, lastPortalVec, teleportDirection), which Teleporter.placeInExistingPortal reads back to line the
 * player up inside the portal on the far side. One per player: the host has one, and so does every EntityPlayerMP
 * on the server, which is why this lives here rather than in dimension.c's statics. */
typedef struct PortalState {
    int in_portal, portal_counter, time_until_portal;
    int last_x, last_y, last_z, have_last;
    double vec_x, vec_y;          /* lastPortalVec */
    int teleport_direction;       /* Facing: the pattern's "forwards" */
} PortalState;

typedef struct Player {
    Entity e;
    /* PlayerCapabilities */
    int disable_damage, is_flying, allow_flying, is_creative, allow_edit;
    float fly_speed, walk_speed;
    int game_type;
    /* inventory */
    ItemStack main[INV_MAIN];
    ItemStack armor[INV_ARMOR];
    ItemStack offhand;
    ItemStack cursor;            /* item held by the mouse in container screens */
    int current_item;
    FoodStats food;
    int xp_level, xp_total; float xp;
    int score;
    /* EntityPlayerSP */
    MovementInput input;
    int sprint_toggle_timer, fly_toggle_timer, sprinting_ticks_left;
    float camera_yaw, prev_camera_yaw;
    float render_arm_yaw, render_arm_pitch, prev_render_arm_yaw, prev_render_arm_pitch;
    float time_in_portal, prev_time_in_portal;
    PortalState portal;             /* dimension.c: the portal this player is standing in, and where it entered */
    int auto_jump_time, auto_jump_enabled;   /* EntityPlayerSP.autoJumpTime / autoJumpEnabled (updateAutoJump) */
    int sprint_key_down;
    int prev_jump_input;
    /* EntityPlayerSP.onLivingUpdate reads movementInput's moveForward and sneak (bl4 / bl3) BEFORE calling
     * updatePlayerMoveState, so the double-tap sprint sees the rising edge. Here the caller refreshes the input
     * between ticks instead, so player_tick records the values at its own end - which is the same instant. */
    float prev_move_forward;
    int prev_sneak_input;
    /* sleeping */
    int sleeping, sleep_timer, bed_x, bed_y, bed_z;
    int spawn_x, spawn_y, spawn_z, spawn_forced, has_spawn;
    /* PlayerControllerMP digging */
    int dig_x, dig_y, dig_z, is_hitting;
    float cur_block_damage, prev_block_damage, step_sound_counter;
    int block_hit_delay;
    int dig_face;
    ItemStack dig_item;             /* PlayerControllerMP.currentItemHittingBlock (a copy) */
    /* interaction */
    int right_click_delay;
    /* EntityPlayerSP.rowingBoat: set by updateRidden (riding a boat with a movement key held), cleared by
     * dismountRidingEntity; read through player_is_rowing_boat */
    int rowing_boat;
    int item_in_use_count;
    /* EntityLivingBase.activeHand + 1 (0: no hand active) and the id / damage of activeItemStack (item_use.c). Per
     * player: the client's own player and every EntityPlayerMP of the server each have their own. */
    int using_hand, using_id, using_damage;
    unsigned using_uid;         /* ItemStack.uid of activeItemStack: updateActiveHand's reference comparison */
    /* EntityPlayerMP's lastHealthScore .. lastExperienceScore: what this player object last wrote to the health,
     * food, air, armor, xp and level criteria (scoreboard.c sb_player_tick; sb_last_set 0 = never: the MIN_VALUEs) */
    int sb_last_set;
    float sb_last_health;
    int sb_last_food, sb_last_air, sb_last_armor, sb_last_xp, sb_last_level;
    int dead, respawn_ticks;
    int death_handled;          /* EntityPlayer.onDeath has run for the current death */
    int seen_credits;           /* EntityPlayerMP.seenCredits ("seenCredits"): the end poem was shown once */
    int horse_jump_counter;     /* EntityPlayerSP.horseJumpPowerCounter */
    float horse_jump_power;     /* EntityPlayerSP.horseJumpPower: the HUD jump bar, 0..1 */
    int last_damage_ticks;
    float last_damage;
    /* entity system (combat.c): attack cooldown, XP sounds, fishing */
    int ticks_since_last_swing;
    int last_held_id, last_held_damage;
    int last_xp_sound;
    int xp_orb_cooldown;
    struct Entity *fishing_hook;
    int is_mp;                  /* an EntityPlayerMP the server serves (server_players.c): its updateFallState is a no-op */
} Player;

Player *player_create(World *w);
void    player_server_tick(Player *p);            /* EntityPlayerMP.onUpdateEntity's EntityPlayer.onUpdate parts */
void    player_add_movement_exhaustion(Player *p, double dx, double dy, double dz);   /* addMovementStat */
void    player_server_travel(Player *p);          /* an EntityPlayerMP's onLivingUpdate movement (no input) */
void    player_inventory_pick_item(Player *p, int slot);   /* InventoryPlayer.pickItem (MC|PickItem) */
void    player_free(Player *p);
void    player_load(Player *p, const Nbt *tag);     /* EntityPlayer.readEntityFromNBT */
Nbt    *player_save(const Player *p, const char *name);
void    player_load_recipe_book(Player *p, const Nbt *tag); /* "recipeBook", after advancements_load */
void    player_load_vehicle(Player *p, const Nbt *tag);     /* "RootVehicle": re-spawns the vehicle and remounts it */
void    player_remove_vehicle_on_logout(Player *p);         /* PlayerList.playerLoggedOut: vehicle leaves the world */
void    player_spawn_at_world_spawn(Player *p);
void    player_set_game_type(Player *p, int type);

/* per-tick (20 Hz) update of the local player: input must be filled before calling */
void    player_tick(Player *p);
ItemStack *player_held(Player *p);
int  player_is_rowing_boat(const Player *p);   /* EntityPlayerSP.isRowingBoat */
void player_update_auto_jump(Player *p, float dx, float dz);   /* EntityPlayerSP.updateAutoJump (after a move) */
float   player_dig_speed(Player *p, BState s);                  /* EntityPlayer.getDigSpeed */
int     player_can_harvest(Player *p, BState s);
float   player_relative_hardness(Player *p, BState s, int x, int y, int z); /* Block.getPlayerRelativeBlockHardness */

/* PlayerControllerMP */
void    player_click_block(Player *p, int x, int y, int z, Facing face);
int     player_damage_block(Player *p, int x, int y, int z, Facing face);   /* continue digging, returns 1 while digging */
void    player_reset_digging(Player *p);
int     player_destroy_block(Player *p, int x, int y, int z);
int     player_use_item_on_block(Player *p, int x, int y, int z, Facing face, Vec3d hit, int hand);
/* deny: bit 0 the block is not activated, bit 1 the item is not used (Forge's RightClickBlock useBlock / useItem) */
int     player_use_item_on_block_ex(Player *p, int x, int y, int z, Facing face, Vec3d hit, int hand, int deny);
int     player_use_item(Player *p, int hand);
void    player_pick_block(Player *p, int x, int y, int z);    /* Minecraft.middleClickMouse on a block */
void    player_pick_entity(Player *p, Entity *e);             /* Minecraft.middleClickMouse on an entity (creative) */
int     player_add_item(Player *p, ItemStack *stack);   /* InventoryPlayer.addItemStackToInventory, returns 1 if fully added */
/* [entities] InventoryPlayer.addItemStackToInventory exactly (off hand merge, creative overflow vanishes, the vanilla
 * return value: true only when the last pass stored something) - item / arrow pickups */
int     player_inv_add_stack(Player *p, ItemStack *stack);
void    player_drop_item(Player *p, int full_stack);
float   player_horse_jump_power(const Player *p);       /* 0..1 while charging a horse jump */
/* EntityPlayer.jump: the upward motion, the sprint nudge, the exhaustion and the stat.jump counter. Single player
 * calls it from the movement tick; the server calls it when a movement packet says the player left the ground. */
void    player_jump(Player *p);
void    player_swing_arm(Player *p);
void    player_swing_hand(Player *p, int hand);               /* EntityPlayerSP.swingArm(EnumHand) */
void    player_item_use_finished(Player *p);                  /* entity status 9: EntityLivingBase.onItemUseFinish */
void    player_respawn(Player *p);
/* PlayerList.recreatePlayerEntity: moves the player back to dimension 0 first, then respawns. Use this rather than
 * player_respawn from the death screen, or a player who died in the Nether or the End respawns there. */
struct Game;
void    game_respawn_player(struct Game *g);
float   player_get_eye_height(const Player *p);

/* EntityPlayer.sendStatusMessage(ITextComponent, actionBar): the component is spelled out, never guessed from a
 * string. A translation's arguments are each a plain value (a number or a name: a string in "with"), a
 * TextComponentString or a TextComponentTranslation. */
enum { STATUS_ARG_STRING, STATUS_ARG_TEXT, STATUS_ARG_KEY };
typedef struct StatusArg { int kind; const char *s; } StatusArg;
typedef struct StatusMessage {
    const char *key;            /* TextComponentTranslation(key, args...), or with key NULL ... */
    const char *text;           /* ... TextComponentString(text) */
    const char *color;          /* the component's TextFormatting colour ("red"), or NULL */
    int nargs;
    const StatusArg *args;
} StatusMessage;
void    player_send_status(Entity *player, const StatusMessage *m, int action_bar);                      /* glue.c */
/* the common case: a translation key without arguments, optionally coloured */
void    player_send_status_key(Entity *player, const char *key, const char *color, int action_bar);   /* glue.c */
/* the component as chat JSON (malloc'd; server_net.c) */
char   *status_message_json(const StatusMessage *m);

/* Client-side reactions to game logic (GUIs, chat); set by the game. */
typedef struct ClientHooks {
    void *ctx;
    void (*open_container)(void *ctx, Player *p, int x, int y, int z, int gui_kind);
    void (*open_sign_editor)(void *ctx, Player *p, int x, int y, int z);
    void (*status_message)(void *ctx, Player *p, const StatusMessage *m, int action_bar);
    void (*change_dimension)(void *ctx, Entity *e, int dimension);
} ClientHooks;
extern ClientHooks g_client_hooks;

/* defined in player.c and used elsewhere (they had no prototype) */
void player_try_pickup(Player *p, Entity *it);

/* glue.c */
ItemStack *player_held_item(Entity *e, int hand);   /* never NULL */
void player_set_held_item(Entity *e, int hand, ItemStack st);   /* takes ownership of st */
int player_add_item_to_inventory(Entity *e, ItemStack *st);   /* 1 if fully added (takes ownership) */
int player_inventory_add(Entity *e, ItemStack *st);   /* InventoryPlayer.addItemStackToInventory: 1 if all stored */
int player_can_eat(Entity *e, int ignore_hunger);
void player_open_container(Entity *e, World *w, int x, int y, int z, int kind);
void player_open_sign_editor(Entity *e, int x, int y, int z);
Entity *world_player_in_bed(World *w, int x, int y, int z);   /* sleeping player whose bedLocation == pos */
int player_can_use_command_block(Entity *player);   /* creative + permission level 2 */
int player_try_sleep(Entity *e, int x, int y, int z);   /* EntityPlayer.SleepResult ordinal */
void player_wake_up_ex(Player *p, int immediately, int set_spawn);   /* EntityPlayer.wakeUpPlayer */
void player_wake_up(Player *p);

/* item_use.c */
int player_is_hand_active(Player *p);
int player_active_hand(Player *p);
void player_set_active_hand(Entity *e, int hand);
void player_update_active_hand(Player *p);
void player_stop_active_hand(Player *p);

#endif
