/* net_client.c - the multiplayer connection state machine (GuiConnecting / NetHandlerLoginClient) and the clientbound
 * play packet handlers (NetHandlerPlayClient), applied to the local World (is_remote = 1) / Player. Nothing in here
 * touches OpenGL or screens directly: renderer and GUI reactions go through g_net_hooks (installed by
 * gui_multiplayer.c), so the whole client can be driven headlessly. Also: the server list ping (ServerPinger). */
#include "portal.h"
#include "mods.h"
#include "net.h"
#include "skins.h"   /* rendering (rnd) */
#include "world.h"
#include "player.h"
#include "entity.h"
#include "events.h"
#include "options.h"
#include "stats.h"          /* SPacketStatistics */
#include "advancements.h"   /* SPacketAdvancementInfo */
#include "maps.h"           /* SPacketMaps */
#include "assets.h"         /* SPacketResourcePackSend: the server pack stacks over the selected ones */
#include "render_tile.h"    /* SPacketBlockAction: chest and shulker lids */
#include "sound.h"          /* Minecraft.loadWorld: SoundHandler.stopSounds */
#include "gui_container.h"
#include "tile_tick.h"
#include "entity_internal.h"
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

NetClient g_net;
NetHooks g_net_hooks;

#define NET_ENTITIES 1   /* multiplayer entity synchronisation (entity_net.c) */

#ifdef NET_ENTITIES
/* entity system (entity*.c); the multiplayer entry points are declared in entity.h (entity_net.c) */
#endif

/* SoundEvent.REGISTRY in registration order (network sound ids) */
static const char *const SOUND_NAMES[] = {
    "ambient.cave", "block.anvil.break", "block.anvil.destroy", "block.anvil.fall", "block.anvil.hit",
    "block.anvil.land", "block.anvil.place", "block.anvil.step", "block.anvil.use", "block.brewing_stand.brew",
    "block.chest.close", "block.chest.locked", "block.chest.open", "block.chorus_flower.death",
    "block.chorus_flower.grow", "block.cloth.break", "block.cloth.fall", "block.cloth.hit", "block.cloth.place",
    "block.cloth.step", "block.comparator.click", "block.dispenser.dispense", "block.dispenser.fail",
    "block.dispenser.launch", "block.enchantment_table.use", "block.end_gateway.spawn", "block.end_portal.spawn",
    "block.end_portal_frame.fill", "block.enderchest.close", "block.enderchest.open", "block.fence_gate.close",
    "block.fence_gate.open", "block.fire.ambient", "block.fire.extinguish", "block.furnace.fire_crackle",
    "block.glass.break", "block.glass.fall", "block.glass.hit", "block.glass.place", "block.glass.step",
    "block.grass.break", "block.grass.fall", "block.grass.hit", "block.grass.place", "block.grass.step",
    "block.gravel.break", "block.gravel.fall", "block.gravel.hit", "block.gravel.place", "block.gravel.step",
    "block.iron_door.close", "block.iron_door.open", "block.iron_trapdoor.close", "block.iron_trapdoor.open",
    "block.ladder.break", "block.ladder.fall", "block.ladder.hit", "block.ladder.place", "block.ladder.step",
    "block.lava.ambient", "block.lava.extinguish", "block.lava.pop", "block.lever.click", "block.metal.break",
    "block.metal.fall", "block.metal.hit", "block.metal.place", "block.metal.step",
    "block.metal_pressureplate.click_off", "block.metal_pressureplate.click_on", "block.note.basedrum",
    "block.note.bass", "block.note.bell", "block.note.chime", "block.note.flute", "block.note.guitar",
    "block.note.harp", "block.note.hat", "block.note.pling", "block.note.snare", "block.note.xylophone",
    "block.piston.contract", "block.piston.extend", "block.portal.ambient", "block.portal.travel",
    "block.portal.trigger", "block.redstone_torch.burnout", "block.sand.break", "block.sand.fall", "block.sand.hit",
    "block.sand.place", "block.sand.step", "block.shulker_box.close", "block.shulker_box.open", "block.slime.break",
    "block.slime.fall", "block.slime.hit", "block.slime.place", "block.slime.step", "block.snow.break",
    "block.snow.fall", "block.snow.hit", "block.snow.place", "block.snow.step", "block.stone.break",
    "block.stone.fall", "block.stone.hit", "block.stone.place", "block.stone.step", "block.stone_button.click_off",
    "block.stone_button.click_on", "block.stone_pressureplate.click_off", "block.stone_pressureplate.click_on",
    "block.tripwire.attach", "block.tripwire.click_off", "block.tripwire.click_on", "block.tripwire.detach",
    "block.water.ambient", "block.waterlily.place", "block.wood.break", "block.wood.fall", "block.wood.hit",
    "block.wood.place", "block.wood.step", "block.wood_button.click_off", "block.wood_button.click_on",
    "block.wood_pressureplate.click_off", "block.wood_pressureplate.click_on", "block.wooden_door.close",
    "block.wooden_door.open", "block.wooden_trapdoor.close", "block.wooden_trapdoor.open", "enchant.thorns.hit",
    "entity.armorstand.break", "entity.armorstand.fall", "entity.armorstand.hit", "entity.armorstand.place",
    "entity.arrow.hit", "entity.arrow.hit_player", "entity.arrow.shoot", "entity.bat.ambient", "entity.bat.death",
    "entity.bat.hurt", "entity.bat.loop", "entity.bat.takeoff", "entity.blaze.ambient", "entity.blaze.burn",
    "entity.blaze.death", "entity.blaze.hurt", "entity.blaze.shoot", "entity.boat.paddle_land",
    "entity.boat.paddle_water", "entity.bobber.retrieve", "entity.bobber.splash", "entity.bobber.throw",
    "entity.cat.ambient", "entity.cat.death", "entity.cat.hiss", "entity.cat.hurt", "entity.cat.purr",
    "entity.cat.purreow", "entity.chicken.ambient", "entity.chicken.death", "entity.chicken.egg",
    "entity.chicken.hurt", "entity.chicken.step", "entity.cow.ambient", "entity.cow.death", "entity.cow.hurt",
    "entity.cow.milk", "entity.cow.step", "entity.creeper.death", "entity.creeper.hurt", "entity.creeper.primed",
    "entity.donkey.ambient", "entity.donkey.angry", "entity.donkey.chest", "entity.donkey.death",
    "entity.donkey.hurt", "entity.egg.throw", "entity.elder_guardian.ambient", "entity.elder_guardian.ambient_land",
    "entity.elder_guardian.curse", "entity.elder_guardian.death", "entity.elder_guardian.death_land",
    "entity.elder_guardian.flop", "entity.elder_guardian.hurt", "entity.elder_guardian.hurt_land",
    "entity.enderdragon.ambient", "entity.enderdragon.death", "entity.enderdragon.flap", "entity.enderdragon.growl",
    "entity.enderdragon.hurt", "entity.enderdragon.shoot", "entity.enderdragon_fireball.explode",
    "entity.endereye.death", "entity.endereye.launch", "entity.endermen.ambient", "entity.endermen.death",
    "entity.endermen.hurt", "entity.endermen.scream", "entity.endermen.stare", "entity.endermen.teleport",
    "entity.endermite.ambient", "entity.endermite.death", "entity.endermite.hurt", "entity.endermite.step",
    "entity.enderpearl.throw", "entity.evocation_fangs.attack", "entity.evocation_illager.ambient",
    "entity.evocation_illager.cast_spell", "entity.evocation_illager.death", "entity.evocation_illager.hurt",
    "entity.evocation_illager.prepare_attack", "entity.evocation_illager.prepare_summon",
    "entity.evocation_illager.prepare_wololo", "entity.experience_bottle.throw", "entity.experience_orb.pickup",
    "entity.firework.blast", "entity.firework.blast_far", "entity.firework.large_blast",
    "entity.firework.large_blast_far", "entity.firework.launch", "entity.firework.shoot", "entity.firework.twinkle",
    "entity.firework.twinkle_far", "entity.generic.big_fall", "entity.generic.burn", "entity.generic.death",
    "entity.generic.drink", "entity.generic.eat", "entity.generic.explode", "entity.generic.extinguish_fire",
    "entity.generic.hurt", "entity.generic.small_fall", "entity.generic.splash", "entity.generic.swim",
    "entity.ghast.ambient", "entity.ghast.death", "entity.ghast.hurt", "entity.ghast.scream", "entity.ghast.shoot",
    "entity.ghast.warn", "entity.guardian.ambient", "entity.guardian.ambient_land", "entity.guardian.attack",
    "entity.guardian.death", "entity.guardian.death_land", "entity.guardian.flop", "entity.guardian.hurt",
    "entity.guardian.hurt_land", "entity.horse.ambient", "entity.horse.angry", "entity.horse.armor",
    "entity.horse.breathe", "entity.horse.death", "entity.horse.eat", "entity.horse.gallop", "entity.horse.hurt",
    "entity.horse.jump", "entity.horse.land", "entity.horse.saddle", "entity.horse.step", "entity.horse.step_wood",
    "entity.hostile.big_fall", "entity.hostile.death", "entity.hostile.hurt", "entity.hostile.small_fall",
    "entity.hostile.splash", "entity.hostile.swim", "entity.husk.ambient", "entity.husk.death", "entity.husk.hurt",
    "entity.husk.step", "entity.illusion_illager.ambient", "entity.illusion_illager.cast_spell",
    "entity.illusion_illager.death", "entity.illusion_illager.hurt", "entity.illusion_illager.mirror_move",
    "entity.illusion_illager.prepare_blindness", "entity.illusion_illager.prepare_mirror", "entity.irongolem.attack",
    "entity.irongolem.death", "entity.irongolem.hurt", "entity.irongolem.step", "entity.item.break",
    "entity.item.pickup", "entity.itemframe.add_item", "entity.itemframe.break", "entity.itemframe.place",
    "entity.itemframe.remove_item", "entity.itemframe.rotate_item", "entity.leashknot.break",
    "entity.leashknot.place", "entity.lightning.impact", "entity.lightning.thunder", "entity.lingeringpotion.throw",
    "entity.llama.ambient", "entity.llama.angry", "entity.llama.chest", "entity.llama.death", "entity.llama.eat",
    "entity.llama.hurt", "entity.llama.spit", "entity.llama.step", "entity.llama.swag", "entity.magmacube.death",
    "entity.magmacube.hurt", "entity.magmacube.jump", "entity.magmacube.squish", "entity.minecart.inside",
    "entity.minecart.riding", "entity.mooshroom.shear", "entity.mule.ambient", "entity.mule.chest",
    "entity.mule.death", "entity.mule.hurt", "entity.painting.break", "entity.painting.place",
    "entity.parrot.ambient", "entity.parrot.death", "entity.parrot.eat", "entity.parrot.fly", "entity.parrot.hurt",
    "entity.parrot.imitate.blaze", "entity.parrot.imitate.creeper", "entity.parrot.imitate.elder_guardian",
    "entity.parrot.imitate.enderdragon", "entity.parrot.imitate.enderman", "entity.parrot.imitate.endermite",
    "entity.parrot.imitate.evocation_illager", "entity.parrot.imitate.ghast", "entity.parrot.imitate.husk",
    "entity.parrot.imitate.illusion_illager", "entity.parrot.imitate.magmacube", "entity.parrot.imitate.polar_bear",
    "entity.parrot.imitate.shulker", "entity.parrot.imitate.silverfish", "entity.parrot.imitate.skeleton",
    "entity.parrot.imitate.slime", "entity.parrot.imitate.spider", "entity.parrot.imitate.stray",
    "entity.parrot.imitate.vex", "entity.parrot.imitate.vindication_illager", "entity.parrot.imitate.witch",
    "entity.parrot.imitate.wither", "entity.parrot.imitate.wither_skeleton", "entity.parrot.imitate.wolf",
    "entity.parrot.imitate.zombie", "entity.parrot.imitate.zombie_pigman", "entity.parrot.imitate.zombie_villager",
    "entity.parrot.step", "entity.pig.ambient", "entity.pig.death", "entity.pig.hurt", "entity.pig.saddle",
    "entity.pig.step", "entity.player.attack.crit", "entity.player.attack.knockback", "entity.player.attack.nodamage",
    "entity.player.attack.strong", "entity.player.attack.sweep", "entity.player.attack.weak",
    "entity.player.big_fall", "entity.player.breath", "entity.player.burp", "entity.player.death",
    "entity.player.hurt", "entity.player.hurt_drown", "entity.player.hurt_on_fire", "entity.player.levelup",
    "entity.player.small_fall", "entity.player.splash", "entity.player.swim", "entity.polar_bear.ambient",
    "entity.polar_bear.baby_ambient", "entity.polar_bear.death", "entity.polar_bear.hurt", "entity.polar_bear.step",
    "entity.polar_bear.warning", "entity.rabbit.ambient", "entity.rabbit.attack", "entity.rabbit.death",
    "entity.rabbit.hurt", "entity.rabbit.jump", "entity.sheep.ambient", "entity.sheep.death", "entity.sheep.hurt",
    "entity.sheep.shear", "entity.sheep.step", "entity.shulker.ambient", "entity.shulker.close",
    "entity.shulker.death", "entity.shulker.hurt", "entity.shulker.hurt_closed", "entity.shulker.open",
    "entity.shulker.shoot", "entity.shulker.teleport", "entity.shulker_bullet.hit", "entity.shulker_bullet.hurt",
    "entity.silverfish.ambient", "entity.silverfish.death", "entity.silverfish.hurt", "entity.silverfish.step",
    "entity.skeleton.ambient", "entity.skeleton.death", "entity.skeleton.hurt", "entity.skeleton.shoot",
    "entity.skeleton.step", "entity.skeleton_horse.ambient", "entity.skeleton_horse.death",
    "entity.skeleton_horse.hurt", "entity.slime.attack", "entity.slime.death", "entity.slime.hurt",
    "entity.slime.jump", "entity.slime.squish", "entity.small_magmacube.death", "entity.small_magmacube.hurt",
    "entity.small_magmacube.squish", "entity.small_slime.death", "entity.small_slime.hurt", "entity.small_slime.jump",
    "entity.small_slime.squish", "entity.snowball.throw", "entity.snowman.ambient", "entity.snowman.death",
    "entity.snowman.hurt", "entity.snowman.shoot", "entity.spider.ambient", "entity.spider.death",
    "entity.spider.hurt", "entity.spider.step", "entity.splash_potion.break", "entity.splash_potion.throw",
    "entity.squid.ambient", "entity.squid.death", "entity.squid.hurt", "entity.stray.ambient", "entity.stray.death",
    "entity.stray.hurt", "entity.stray.step", "entity.tnt.primed", "entity.vex.ambient", "entity.vex.charge",
    "entity.vex.death", "entity.vex.hurt", "entity.villager.ambient", "entity.villager.death", "entity.villager.hurt",
    "entity.villager.no", "entity.villager.trading", "entity.villager.yes", "entity.vindication_illager.ambient",
    "entity.vindication_illager.death", "entity.vindication_illager.hurt", "entity.witch.ambient",
    "entity.witch.death", "entity.witch.drink", "entity.witch.hurt", "entity.witch.throw", "entity.wither.ambient",
    "entity.wither.break_block", "entity.wither.death", "entity.wither.hurt", "entity.wither.shoot",
    "entity.wither.spawn", "entity.wither_skeleton.ambient", "entity.wither_skeleton.death",
    "entity.wither_skeleton.hurt", "entity.wither_skeleton.step", "entity.wolf.ambient", "entity.wolf.death",
    "entity.wolf.growl", "entity.wolf.howl", "entity.wolf.hurt", "entity.wolf.pant", "entity.wolf.shake",
    "entity.wolf.step", "entity.wolf.whine", "entity.zombie.ambient", "entity.zombie.attack_door_wood",
    "entity.zombie.attack_iron_door", "entity.zombie.break_door_wood", "entity.zombie.death", "entity.zombie.hurt",
    "entity.zombie.infect", "entity.zombie.step", "entity.zombie_horse.ambient", "entity.zombie_horse.death",
    "entity.zombie_horse.hurt", "entity.zombie_pig.ambient", "entity.zombie_pig.angry", "entity.zombie_pig.death",
    "entity.zombie_pig.hurt", "entity.zombie_villager.ambient", "entity.zombie_villager.converted",
    "entity.zombie_villager.cure", "entity.zombie_villager.death", "entity.zombie_villager.hurt",
    "entity.zombie_villager.step", "item.armor.equip_chain", "item.armor.equip_diamond", "item.armor.equip_elytra",
    "item.armor.equip_generic", "item.armor.equip_gold", "item.armor.equip_iron", "item.armor.equip_leather",
    "item.bottle.empty", "item.bottle.fill", "item.bottle.fill_dragonbreath", "item.bucket.empty",
    "item.bucket.empty_lava", "item.bucket.fill", "item.bucket.fill_lava", "item.chorus_fruit.teleport",
    "item.elytra.flying", "item.firecharge.use", "item.flintandsteel.use", "item.hoe.till", "item.shield.block",
    "item.shield.break", "item.shovel.flatten", "item.totem.use", "music.creative", "music.credits", "music.dragon",
    "music.end", "music.game", "music.menu", "music.nether", "record.11", "record.13", "record.blocks", "record.cat",
    "record.chirp", "record.far", "record.mall", "record.mellohi", "record.stal", "record.strad", "record.wait",
    "record.ward", "ui.button.click", "ui.toast.in", "ui.toast.out", "ui.toast.challenge_complete", "weather.rain",
    "weather.rain.above",
};
static const int SOUND_EVENT_COUNT = (int)(sizeof SOUND_NAMES / sizeof SOUND_NAMES[0]);

#define READ_TIMEOUT 30.0          /* ReadTimeoutHandler(30) */

/* ================================================================== helpers */
static void set_status(Game *g, const char *msg) {
    snprintf(g_net.status, sizeof g_net.status, "%s", msg);
    if (g_net_hooks.status) g_net_hooks.status(g, msg);
}

static const char *tr(const char *key, const char *fallback) {
    const char *s = net_translate ? net_translate(key) : NULL;
    return s && strcmp(s, key) ? s : fallback;
}

static void send_packet(int id, Buf *b) {
    if (g_net.state == NET_LOGIN || g_net.state == NET_PLAY) net_conn_send(&g_net.conn, id, b->data, b->len);
    buf_free(b);
}

static void set_stack(ItemStack *dst, ItemStack src) {
    stack_free(dst);
    *dst = src;
}

void net_set_username(const char *name) {
    snprintf(g_net.username, sizeof g_net.username, "%s", name && name[0] ? name : "Player");
}

int net_active(void) { return g_net.state != NET_IDLE; }
int net_is_local(void) { return g_net.state != NET_IDLE && g_net.local; }
int net_in_play(void) { return g_net.state == NET_PLAY && g_net.game && g_net.game->world; }

int net_player_ready(void) {
    Game *g = g_net.game;
    if (!net_in_play() || !g->player || !g_net.done_loading_terrain) return 0;
    Entity *e = &g->player->e;
    return world_get_chunk_if_loaded(g->world, (int)floor(e->posX) >> 4, (int)floor(e->posZ) >> 4) != NULL;
}

/* ================================================================== world lifecycle */
static World *create_remote_world(Game *g, int dimension, int game_type, int difficulty, int hardcore, const char *level_type) {
    World *w = xcalloc(1, sizeof *w);
    world_adopt(w);                 /* destroy_world closes it with world_close */
    w->dimension = dimension;
    w->has_sky_light = world_dimension_has_sky(dimension);
    w->is_remote = 1;
    w->read_only = 1;
    jr_seed(&w->rand, (int64_t)(net_time() * 1000003.0));
    w->update_lcg = jr_next_int(&w->rand);
    snprintf(w->info.level_name, sizeof w->info.level_name, "MpServer");
    snprintf(w->info.generator_name, sizeof w->info.generator_name, "%s", level_type && level_type[0] ? level_type : "default");
    w->info.game_type = game_type;
    w->info.difficulty = difficulty;
    w->info.hardcore = hardcore;
    w->info.spawn_x = 8; w->info.spawn_y = 64; w->info.spawn_z = 8;
    w->info.initialized = 1;
    w->game = g;
    world_calculate_skylight_subtracted(w, 1.0f);
    if (g_mods_world_hook) g_mods_world_hook(w, 0);   /* WorldEvent.Load on the client */
    return w;
}

static void destroy_world(Game *g, World *w, int free_player) {
    if (!w) return;
    sound_stop_all();           /* Minecraft.loadWorld: SoundHandler.stopSounds before the world changes */
    if (g_net_hooks.world_destroying) g_net_hooks.world_destroying(g, w);
    Player *p = g->player;
    if (p && p->e.world == w) world_remove_entity_ptr(w, &p->e);
    maps_free(w);               /* the WorldClient's own MapStorage: whatever SPacketMaps put there */
    world_free_entities(w);
    world_close(w);
    if (g->world == w) g->world = NULL;
    if (free_player && p) {
        player_free(p);
        g->player = NULL;
    }
}

static void clear_trades(void);          /* custom payload section */
static void decoder_bad_id(Game *g, int id);   /* the decoder's checks, before net_poll */
/* set by handle_play when it drops a packet unread on purpose (a world-bound packet before SPacketJoinGame) */
static int g_packet_unread;
static void scoreboard_clear(void);
static const char *score_lookup(const char *entry, const char *objective);

static void clear_window(void) {
    for (int i = 0; i < NET_MAX_WINDOW_SLOTS; i++) stack_free(&g_net.window_items[i]);
    clear_trades();
    g_net.window_item_count = 0;
    g_net.window_id = 0;
    g_net.window_type[0] = 0;
    g_net.window_title[0] = 0;
    g_net.window_slot_count = 0;
    g_net.window_layout_count = 0;
    memset(g_net.window_props, 0, sizeof g_net.window_props);
}

/* SPacketOpenWindow's work: the window the server opened, shown as vanilla's screen of its type - also for a Forge
 * mod's IGuiHandler that hands back vanilla's own screen class for the window (GuiCrafting: forge_bridge.c) [fgmisc] */
void net_client_open_window(Game *g, int window, const char *type, const char *title, int slots, int entity) {
    clear_window();
    g_net.window_id = window;
    snprintf(g_net.window_type, sizeof g_net.window_type, "%s", type);
    snprintf(g_net.window_title, sizeof g_net.window_title, "%s", title);
    g_net.window_slot_count = slots;
    g_net.window_entity_id = entity;
    if (g_net_hooks.open_window) g_net_hooks.open_window(g, window, type, title, slots, entity);
}

/* a mod's message over "SC|net" (sc.net, mods.h): mod_lua.c sets it; NULL without the mod layer */
void (*g_mods_net_client_hook)(const uint8_t *data, size_t len);
/* a mod's named channel (mods.h, mods_net.c sets it); NULL without the mod layer */
int (*g_mods_channel_client_hook)(const char *channel, const uint8_t *data, size_t len);

/* FML's OpenGui: the Forge layer builds the mod's screen (src/forge/forge_bridge.c); NULL without one */
void (*g_net_forge_open_gui)(Game *g, int window_id, const char *mod, int gui_id, int x, int y, int z);

/* A mod opened a container window by its own packet (not SPacketOpenWindow or FML's OpenGui): from here on the
 * window's packets are for it */
void net_adopt_window(int window_id, const char *type) {
    if (window_id == g_net.window_id) return;
    clear_window();
    g_net.window_id = window_id;
    snprintf(g_net.window_type, sizeof g_net.window_type, "%s", type ? type : "forge:");
}

static void profile_names_clear(void);
/* Everything a new SPacketJoinGame starts over. g_net.local is deliberately not in here: it says which transport
 * this connection uses (Minecraft.isIntegratedServerRunning, not a per-session value), and a Join Game packet
 * arrives on the loopback pipe too - once at login and again on every respawn and dimension change. Clearing it
 * here made net_is_local() false for the whole of single player, and with it the pause menu's "Save and Quit to
 * Title" became "Disconnect" (leaving the integrated server running with the world unsaved and showing the server
 * list), "Open to LAN" greyed out, and Minecraft.isGamePaused false so the pause screen no longer paused the
 * game. net_client_start / net_client_start_local set it and net_disconnect clears it. */
static void reset_session_state(void) {
    clear_window();
    profile_names_clear();
    scoreboard_clear();
    inventory_craft_reset();   /* [items] a new EntityPlayerSP's empty ContainerPlayer */
    free(g_net.players);
    g_net.players = NULL;
    g_net.player_count = g_net.player_cap = 0;
    memset(g_net.boss_bars, 0, sizeof g_net.boss_bars);
    g_net.title[0] = g_net.subtitle[0] = 0;
    g_net.title_ticks = 0;
    g_net.title_fade_in = 10; g_net.title_stay = 70; g_net.title_fade_out = 20;   /* GuiIngame.setDefaultTitlesTimes */
    g_net.tab_header[0] = g_net.tab_footer[0] = 0;
    g_net.done_loading_terrain = 0;
    g_net.have_last = 0;
    g_net.last_x = g_net.last_y = g_net.last_z = 0;
    g_net.last_yaw = g_net.last_pitch = 0;
    g_net.position_ticks = g_net.prev_on_ground = g_net.server_sprint = g_net.server_sneak = 0;
    g_net.server_flying = 0;
    g_net.last_held_slot = 0;
    g_net.action_number = 0;
    g_net.daylight_cycle = 1;
    g_net.keep_alives_answered = g_net.teleports_confirmed = g_net.chunks_received = g_net.chat_received = 0;
    g_net.statistics_received = g_net.advancements_received = g_net.maps_received = g_net.payloads_ignored = 0;
    g_net.effects_received = g_net.attributes_received = g_net.vehicle_moves = g_net.books_opened = 0;
    g_net.last_chat[0] = 0;
    g_net.server_brand[0] = 0;
    g_net.completion_count = g_net.completion_serial = 0;
    g_net.camera_entity_id = 0;
    g_net.close_suppress = 0;
    g_net.selected_advancement_tab[0] = 0;
    memset(g_net.cooldowns, 0, sizeof g_net.cooldowns);
}

/* ================================================================== connect / disconnect */
int net_client_start(Game *g, const char *host, int port, const char *username) {
    if (g_net.state != NET_IDLE) net_disconnect(g, NULL);
    reset_session_state();
    g_net.game = g;
    g_net.local = 0;                   /* a real server: not Minecraft.isIntegratedServerRunning */
    snprintf(g_net.host, sizeof g_net.host, "%s", host);
    g_net.port = port > 0 ? port : NET_DEFAULT_PORT;
    if (username) net_set_username(username);
    else if (!g_net.username[0]) net_set_username("Player");
    g_net.conn.sock = NET_INVALID_SOCKET;
    g_net.conn.closed = 1;
    net_score_lookup = score_lookup;   /* TextComponentScore resolution for chat components */
    g_net.connector = net_connector_start(g_net.host, g_net.port, 30000);   /* Netty's CONNECT_TIMEOUT_MILLIS default */
    g_net.state = NET_CONNECTING;
    g_net.state_time = net_time();
    log_info("net: connecting to %s, %d as %s", g_net.host, g_net.port, g_net.username);
    set_status(g, tr("connect.connecting", "Connecting to the server..."));
    return 1;
}

/* NetworkManager.provideLocalClient / NetworkSystem.addLocalEndpoint: no connector, no socket, no compression and
 * no encryption - the handshake and login are the ordinary ones, straight into the pipe the server accepted.
 * server_accept_local arrives as a pointer the integrated server installs when it starts, the way net_translate
 * and net_score_lookup are installed: the client half links and is tested without the server. */
int (*net_local_endpoint)(NetConn *client, char *err, size_t errlen);

/* NetHandlerPlayClient.handleKeepAlive has no checkThreadAndEnqueue: Netty runs it on the channel's event loop, so
 * the answer goes out the moment the keep-alive arrives, however long the client's main thread is busy - a world
 * loading, a long frame, a garbage collection in the Forge layer's JVM, a window being dragged. Answered from
 * net_poll instead, a main thread stuck for 15 s let the server's next keep-alive find the last one still pending
 * and drop the player with "Timed out". The pipe calls this on the server's thread as the packet is written, and a
 * socket connection's reader thread as the packet is decoded (net.h: NetPipeIoHandler, net_conn_start_reader). */
static int keepalive_io_handler(int id, const uint8_t *payload, size_t len, int *reply_id, Buf *reply) {
    if (id != SP_KEEP_ALIVE || len != 8) return 0;   /* 0x1F clientbound is SPacketKeepAlive only in PLAY */
    pw_bytes(reply, payload, len);                    /* CPacketKeepAlive(packet.getId()) */
    *reply_id = CP_KEEP_ALIVE;
    sc_atomic_fetch_add(&g_net.keep_alives_answered, 1, SC_ATOMIC_RELAXED);
    return 1;
}

int net_client_start_local(Game *g, const char *username) {
    if (g_net.state != NET_IDLE) net_disconnect(g, NULL);
    reset_session_state();
    g_net.game = g;
    g_net.local = 1;
    snprintf(g_net.host, sizeof g_net.host, "local");
    g_net.port = 0;
    if (username && username[0]) net_set_username(username);
    else if (!g_net.username[0]) net_set_username("Player");
    memset(&g_net.conn, 0, sizeof g_net.conn);
    g_net.conn.sock = NET_INVALID_SOCKET;
    g_net.conn.compression = -1;
    char err[256] = "no integrated server";
    if (!net_local_endpoint || net_local_endpoint(&g_net.conn, err, sizeof err) != 0) {
        log_warn("net: the integrated server refused the loopback connection: %s", err);
        g_net.local = 0;
        return 0;
    }
    net_conn_set_pipe_io_handler(&g_net.conn, keepalive_io_handler);
    net_score_lookup = score_lookup;
    g_net.state = NET_LOGIN;
    g_net.state_time = g_net.last_packet_time = net_time();
    log_info("net: joining the integrated server as %s", g_net.username);
    Buf b = {0};
    pw_varint(&b, NET_PROTOCOL_VERSION);
    fml_write_handshake_host(&b, g_net.host);   /* [fgmisc] C00Handshake: FML's marker when modded */
    pw_i16(&b, g_net.port);
    pw_varint(&b, 2);
    send_packet(0x00, &b);
    b = (Buf){0};
    pw_string(&b, g_net.username);
    send_packet(LOGIN_C_START, &b);
    return 1;
}

static void rp_clear(Game *g, int answer);   /* ResourcePackRepository.clearResourcePack (below) */

void net_disconnect(Game *g, const char *reason) {
    if (!g) g = g_net.game;
    if (g_net.state == NET_IDLE && !(g && g->world && g->world->is_remote)) return;
    if (g_net.connector) { net_connector_cancel(g_net.connector); g_net.connector = NULL; }
    if (!g_net.conn.closed || g_net.conn.sock != NET_INVALID_SOCKET) {
        net_conn_flush_blocking(&g_net.conn, 200);
        net_conn_close(&g_net.conn);
    }
    g_net.state = NET_IDLE;
    mods_event_client_connection(0, g_net.local);   /* FML's ClientDisconnectionFromServerEvent */
    fml_client_reset();                /* [fgmisc] the server's numbers go with the connection */
    adv_client_end();                  /* the ClientAdvancementManager goes with the connection */
    if (reason) log_info("net: disconnected: %s", reason);
    else log_info("net: disconnected");
    if (g && g->world && g->world->is_remote) destroy_world(g, g->world, 1);
    rp_clear(g, 0);                    /* Minecraft.loadWorld(null): ResourcePackRepository.clearResourcePack */
    reset_session_state();
    g_net.local = 0;                   /* the session is over; the next one says what it is */
    if (reason && g && g_net_hooks.disconnected) g_net_hooks.disconnected(g, reason);
}

static void disconnect_json(Game *g, const char *json) {
    char *s = net_text_format_json(json);
    net_disconnect(g, s);
    free(s);
}

/* ================================================================== serverbound helpers used by handlers */
static void send_brand_and_settings(void) {
    net_send_client_settings();
    Buf data = {0};
    pw_string(&data, g_fml_hooks ? "fml,forge" : "vanilla");   /* ClientBrandRetriever.getClientModName (Forge's) */
    net_send_custom_payload("MC|Brand", data.data, data.len);
    buf_free(&data);
}

/* ================================================================== login */
static void handle_login(Game *g, int id, PRead *r) {
    switch (id) {
    case LOGIN_S_DISCONNECT: {
        char *json = pr_string_alloc(r, 32767);
        disconnect_json(g, json);
        free(json);
        return;
    }
    case LOGIN_S_ENCRYPTION_REQUEST: {
        char server_id[64];
        pr_string(r, server_id, sizeof server_id, 20);
        size_t key_len, token_len;
        uint8_t *key = pr_bytearray(r, &key_len, 4096);
        uint8_t *token = pr_bytearray(r, &token_len, 1024);
        RsaKey rsa;
        uint8_t secret[16], enc_secret[1024], enc_token[1024];
        if (r->err || !key || !token || rsa_key_from_der(&rsa, key, key_len) != 0 || !net_random_bytes(secret, 16)) {
            free(key); free(token);
            net_disconnect(g, "Invalid encryption request from server");
            return;
        }
        char hash[42];
        mc_server_hash(server_id, secret, 16, key, key_len, hash);
        /* NetHandlerLoginClient would now POST to sessionserver.mojang.com/session/minecraft/join with the
         * access token and this hash. SlopCraft has no Mojang account support, so online-mode servers will
         * answer with "Failed to verify username!". */
        log_warn("net: server requested encryption (server hash %s); Mojang session authentication is not supported", hash);
        set_status(g, tr("connect.encrypting", "Encrypting..."));
        int n1 = rsa_encrypt_pkcs1(&rsa, secret, 16, enc_secret, sizeof enc_secret);
        int n2 = rsa_encrypt_pkcs1(&rsa, token, token_len, enc_token, sizeof enc_token);
        free(key); free(token);
        if (n1 < 0 || n2 < 0) { net_disconnect(g, "Encryption failed"); return; }
        Buf b = {0};
        pw_bytearray(&b, enc_secret, (size_t)n1);
        pw_bytearray(&b, enc_token, (size_t)n2);
        send_packet(LOGIN_C_ENCRYPTION_RESPONSE, &b);
        net_conn_enable_encryption(&g_net.conn, secret);
        return;
    }
    case LOGIN_S_SUCCESS: {
        char uuid[64], name[32];
        pr_string(r, uuid, sizeof uuid, 36);
        pr_string(r, name, sizeof name, 16);
        log_info("net: logged in as %s (%s)", name, uuid);
        g_net.have_uuid = net_uuid_parse(uuid, g_net.uuid);
        /* NetHandlerLoginClient.handleLoginSuccess adopts the profile the server assigns. A server (or a proxy in
         * front of one) may hand back a different spelling of the name than we sent; keeping our own would leave
         * the client's idea of itself out of step with the server's for chat, teams and the scoreboard. */
        if (name[0] && strcmp(name, g_net.username)) {
            log_warn("net: server assigned the name %s (we sent %s); using the server's", name, g_net.username);
            net_set_username(name);
        }
        g_net.state = NET_PLAY;
        g_net.state_time = net_time();
        fml_client_begin(g_net.local);   /* [fgmisc] FMLNetworkHandler.fmlClientHandshake */
        /* from here a remote connection is read on a network thread of its own, as Netty's I/O thread reads it:
         * the keep-alive is answered there and ReadTimeoutHandler(30) measured there, whatever this thread is
         * doing. The compression threshold and the cipher are settled by now (both are login-only). */
        if (!g_net.conn.pipe) net_conn_set_id_limit(&g_net.conn, SP_COUNT);   /* the play state's decoder */
        if (!g_net.conn.pipe && net_conn_start_reader(&g_net.conn, keepalive_io_handler, READ_TIMEOUT) != 0)
            log_warn("net: no network thread for the connection; it is read from the main thread");
        set_status(g, tr("connect.joining", "Joining world..."));
        return;
    }
    case LOGIN_S_COMPRESSION:
        g_net.conn.compression = pr_varint(r);
        if (g_net.conn.compression < 0) g_net.conn.compression = -1;
        return;
    default:
        decoder_bad_id(g, id);
        return;
    }
}

/* ================================================================== chunks */
static void chunk_height_map(Chunk *c) {
    int top = 0;
    for (int i = CHUNK_SECTIONS - 1; i >= 0; i--) if (c->sections[i]) { top = c->sections[i]->y_base; break; }
    c->height_map_min = INT_MAX;   /* Integer.MAX_VALUE: no column has a block */
    for (int lz = 0; lz < 16; lz++)
        for (int lx = 0; lx < 16; lx++) {
            int h = 0;
            for (int y = top + 16; y > 0; y--) {
                ChunkSection *s = c->sections[(y - 1) >> 4];
                if (!s) continue;
                uint16_t v = s->blocks[(((y - 1) & 15) << 8) | (lz << 4) | lx];
                if (!v) continue;
                if (blk_light_opacity(block_state_from_legacy(v >> 4, v & 15)) != 0) { h = y; break; }
            }
            c->height_map[(lz << 4) | lx] = h;
            c->precipitation_height[lx + (lz << 4)] = -999;
            if (h < c->height_map_min) c->height_map_min = h;
        }
}

/* NetHandlerPlayClient.handleUpdateTileEntity: world.getTileEntity(pos) (created for a tile entity block), and only
 * when the action names that tile entity's class (1 spawner, 2 command block, 3 beacon, 4 skull, 5 flower pot,
 * 6 banner, 7 structure block, 8 end gateway, 9 sign, 10 shulker box, 11 bed) its readFromNBT runs. Tile entities are
 * kept as their NBT here, so readFromNBT is a replacement of the compound, except for the keys that class only reads
 * when present (kept when the update lacks them). */
/* mods_tiles.c: SPacketUpdateTileEntity for a mod's tile entity; NULL without the mod layer */
int (*g_mods_tile_client_hook)(World *w, int x, int y, int z, int action, const struct Nbt *tag);
/* mods_tiles.c: a mod's tile entity tag in SPacketChunkData */
int (*g_mods_tile_chunk_tag_hook)(World *w, const struct Nbt *tag);

static const char *const TILE_UPDATE_IDS[12] = {NULL, "minecraft:mob_spawner", "minecraft:command_block",
    "minecraft:beacon", "minecraft:skull", "minecraft:flower_pot", "minecraft:banner", "minecraft:structure_block",
    "minecraft:end_gateway", "minecraft:sign", "minecraft:shulker_box", "minecraft:bed"};

static void update_tile_entity_locked(World *w, int action, const Nbt *tag, int x, int y, int z);

/* (the compound is edited under tile_client_lock: the chunk mesh threads read flower pots) */
static void update_tile_entity(World *w, int action, const Nbt *tag, int x, int y, int z) {
    if (g_mods_tile_client_hook && g_mods_tile_client_hook(w, x, y, z, action, tag)) return;   /* a mod's tile */
    if (!tag || tag->type != TAG_COMPOUND || action < 1 || action > 11) return;
    tile_client_lock(w);
    update_tile_entity_locked(w, action, tag, x, y, z);
    tile_client_unlock(w);
}

static void update_tile_entity_locked(World *w, int action, const Nbt *tag, int x, int y, int z) {
    const char *const *IDS = TILE_UPDATE_IDS;
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (!t || strcmp(nbt_string(t, "id", ""), IDS[action])) return;
    Nbt *keep = nbt_new(TAG_COMPOUND, NULL);
    const char *optional[4] = {NULL, NULL, NULL, NULL};
    switch (action) {
    case 1:   /* MobSpawnerBaseLogic.readFromNBT: nextSpawnData only from SpawnData, or from SpawnPotentials */
        if (!nbt_get(tag, "SpawnData") && !(nbt_get(tag, "SpawnPotentials") && nbt_get(tag, "SpawnPotentials")->count > 0))
            optional[0] = "SpawnData";
        break;
    case 2: optional[0] = "CustomName"; optional[1] = "TrackOutput"; optional[2] = "CommandStats"; break;
    case 4: if (!nbt_get(tag, "ExtraType")) optional[0] = "Owner"; break;   /* the profile stays without Owner / ExtraType */
    case 8: optional[0] = "ExitPortal"; break;
    case 9: optional[0] = "CommandStats"; break;
    case 10: optional[0] = "CustomName"; break;
    default: break;
    }
    for (int k = 0; k < 4 && optional[k]; k++) {
        const Nbt *old = nbt_get(t, optional[k]);
        if (old && !nbt_get(tag, optional[k])) nbt_add(keep, nbt_clone(old));
    }
    /* TileEntity.readFromNBT takes x / y / z from the tag; id comes with it too (writeToNBT) */
    for (int i = t->count - 1; i >= 0; i--) {
        const char *n = t->children[i]->name;
        if (n && (!strcmp(n, "id") || !strcmp(n, "x") || !strcmp(n, "y") || !strcmp(n, "z"))) continue;
        nbt_free(t->children[i]);
        memmove(t->children + i, t->children + i + 1, sizeof(Nbt *) * (size_t)(t->count - i - 1));
        t->count--;
    }
    for (int i = 0; i < tag->count; i++) if (tag->children[i]->name) nbt_add(t, nbt_clone(tag->children[i]));
    for (int i = 0; i < keep->count; i++) nbt_add(t, nbt_clone(keep->children[i]));
    nbt_free(keep);
    Chunk *c = world_get_chunk_if_loaded(w, x >> 4, z >> 4);
    if (c) c->is_modified = 1;
}

/* NetHandlerPlayClient.handleChunkData's tile entity tags: world.getTileEntity(pos) (made for a tile entity block)
 * and handleUpdateTag, which is readFromNBT - the class's own rules for the eleven classes above, and for the rest
 * the compound replaced (the update tag of a chest or a furnace is only its id and position, so the client's copy is
 * reset as vanilla's readFromNBT resets it) */
static void chunk_tile_entity(World *w, const Nbt *tag, int x, int y, int z) {
    if (!tag || tag->type != TAG_COMPOUND) return;
    const char *id = nbt_string(tag, "id", "");
    for (int a = 1; a <= 11; a++)
        if (!strcmp(id, TILE_UPDATE_IDS[a])) { update_tile_entity(w, a, tag, x, y, z); return; }
    tile_client_lock(w);
    Nbt *t = tile_get_or_create(w, x, y, z);
    if (t) {
        for (int i = t->count - 1; i >= 0; i--) {
            const char *n = t->children[i]->name;
            if (n && (!strcmp(n, "id") || !strcmp(n, "x") || !strcmp(n, "y") || !strcmp(n, "z"))) continue;
            nbt_free(t->children[i]);
            memmove(t->children + i, t->children + i + 1, sizeof(Nbt *) * (size_t)(t->count - i - 1));
            t->count--;
        }
        for (int i = 0; i < tag->count; i++) {
            const char *n = tag->children[i]->name;
            if (!n || !strcmp(n, "id") || !strcmp(n, "x") || !strcmp(n, "y") || !strcmp(n, "z")) continue;
            nbt_add(t, nbt_clone(tag->children[i]));
        }
    }
    tile_client_unlock(w);
}

static void nbt_free_void(void *t) { nbt_free(t); }

static void handle_chunk_data(Game *g, PRead *r) {
    World *w = g->world;
    int cx = pr_i32(r), cz = pr_i32(r);
    int full = pr_bool(r);
    int mask = pr_varint(r);
    int32_t size = pr_varint(r);
    if (!r->err && size > 0x200000) {
        /* SPacketChunkData.readPacketData throws; the decoder's DecoderException reaches NetworkManager.exceptionCaught,
         * which closes the connection with disconnect.genericReason "Internal Exception: " + the exception */
        net_disconnect(g, "Internal Exception: io.netty.handler.codec.DecoderException: java.lang.RuntimeException: "
                          "Chunk Packet trying to allocate too much memory on read.");
        return;
    }
    if (r->err || size < 0) return;
    const uint8_t *data = pr_ptr(r, (size_t)size);
    if (!data) return;
    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
    if (!c && !full) {
        /* vanilla writes into the empty chunk and loses the data; the block entity list is still read */
        int32_t skip = pr_varint(r);
        for (int i = 0; i < skip && !r->err; i++) nbt_free(pr_nbt(r));
        return;
    }
    if (!c) {
        c = world_get_chunk(w, cx, cz);   /* no save dir, no generator: an empty chunk */
    } else if (full) {
        if (g_mods_tile_chunk_hook) g_mods_tile_chunk_hook(w, c, 0);   /* the mods' tiles of the old chunk go */
        /* a mesh build may be reading the old list (a flower pot's tint) or a section: retired, not freed */
        world_retire(w, c->tile_entities_nbt, nbt_free_void);
        c->tile_entities_nbt = NULL;
        c->te_gen++;   /* [simperf] tile_list_changed */
    }
    PRead cr;
    pr_init(&cr, data, (size_t)size);
    for (int sy = 0; sy < CHUNK_SECTIONS; sy++) {
        if (!(mask & (1 << sy))) {
            if (full && c->sections[sy]) { world_retire(w, c->sections[sy], free); c->sections[sy] = NULL; }
            continue;
        }
        ChunkSection *s = c->sections[sy];
        if (!s) {
            s = c->sections[sy] = xcalloc(1, sizeof *s);
            s->y_base = sy << 4;
        }
        if (net_read_block_states(&cr, s->blocks) != 0) break;
        pr_bytes(&cr, s->block_light, 2048);
        if (w->has_sky_light) pr_bytes(&cr, s->sky_light, 2048);
        section_recalc_refs(s);
    }
    if (full) pr_bytes(&cr, c->biomes, 256);
    if (cr.err) log_warn("net: malformed chunk data for %d,%d", cx, cz);
    c->terrain_populated = 1;
    c->light_populated = 1;
    /* handleChunkData: chunk.resetRelightChecks() for a partial chunk or outside WorldProviderSurface; the client's
     * WorldClient.updateBlocks sweep (world_client_update_blocks) then relights it */
    if (!full || w->dimension != 0) c->queued_light_checks = 0;
    c->is_modified = 0;
    c->loaded = 1;
    chunk_height_map(c);
    for (int i = 0; i < CHUNK_SECTIONS; i++) c->dirty_sections[i] = 1;
    w->render_dirty_gen++;   /* world.h: the renderer's rebuild scan */
    if (!full && g_mods_tile_chunk_hook) g_mods_tile_chunk_hook(w, c, 2);   /* the mods' tiles whose blocks went */
    int32_t n = pr_varint(r);
    for (int i = 0; i < n && !r->err; i++) {
        Nbt *t = pr_nbt(r);
        /* a mod's tile is made (or updated) from the tag the server sent; the rest are the engine's records */
        if (t && !(g_mods_tile_chunk_tag_hook && g_mods_tile_chunk_tag_hook(w, t)))
            chunk_tile_entity(w, t, (int)nbt_int(t, "x", 0), (int)nbt_int(t, "y", 0), (int)nbt_int(t, "z", 0));
        nbt_free(t);
    }
    if (g_mods_models_chunk_hook) g_mods_models_chunk_hook(w, c);  /* and the models that follow them */
    world_mark_render_dirty(w, cx * 16, 0, cz * 16, cx * 16 + 15, 255, cz * 16 + 15);
    g_net.chunks_received++;
}

static BState state_from_id(int32_t id) {
    id = fml_block_in(id);   /* [fgmisc] the server's numbers (FML's registry sync) */
    return block_state_from_legacy((id >> 4) & 0xFFF, id & 15);
}

static void set_block_remote(World *w, int x, int y, int z, int32_t state_id) {
    if (y < 0 || y >= 256 || !world_get_chunk_if_loaded(w, x >> 4, z >> 4)) return;
    world_set_state(w, x, y, z, state_from_id(state_id), 3);
}

/* ================================================================== inventory */
ItemStack *net_player_container_slot(Player *p, int slot) {
    if (!p) return NULL;
    if (slot >= 0 && slot <= 4) return inventory_craft_slot(slot);   /* [items] what the inventory screen shows */
    if (slot >= 5 && slot <= 8) return &p->armor[8 - slot];          /* 5 head .. 8 feet; armor[0] = feet */
    if (slot >= 9 && slot <= 35) return &p->main[slot];
    if (slot >= 36 && slot <= 44) return &p->main[slot - 36];
    if (slot == 45) return &p->offhand;
    return NULL;
}

static int window_container_size(void) {
    if (g_net.window_slot_count > 0) return g_net.window_slot_count;
    const char *t = g_net.window_type;
    if (!strcmp(t, "minecraft:crafting_table")) return 10;
    if (!strcmp(t, "minecraft:enchanting_table")) return 2;
    if (!strcmp(t, "minecraft:anvil") || !strcmp(t, "minecraft:villager") || !strcmp(t, "minecraft:furnace")) return 3;
    if (!strcmp(t, "minecraft:beacon")) return 1;
    if (!strcmp(t, "minecraft:brewing_stand") || !strcmp(t, "minecraft:hopper")) return 5;
    return 0;
}

ItemStack *net_window_slot(int window_id, int slot) {
    Game *g = g_net.game;
    if (window_id == 0) return g ? net_player_container_slot(g->player, slot) : NULL;
    if (window_id != g_net.window_id || slot < 0 || slot >= NET_MAX_WINDOW_SLOTS) return NULL;
    return &g_net.window_items[slot];
}

/* player inventory part of an open container mirrors InventoryPlayer (the slots share the same inventory) */
static void window_mirror_player(Player *p, int slot, const ItemStack *st) {
    if (g_net.window_layout_count > 0) {
        /* a Forge window: the mod's Container says which of its slots are the player's */
        int code = slot < g_net.window_layout_count ? g_net.window_layout[slot] : 0;
        if (!p || code >= 0) return;
        int j = -1 - code;
        ItemStack *dst = j < 36 ? &p->main[j] : j < 40 ? &p->armor[j - 36] : &p->offhand;
        set_stack(dst, stack_copy(st));
        return;
    }
    int base = window_container_size();
    if (!p || slot < base) return;
    int k = slot - base;
    ItemStack *dst = k < 27 ? &p->main[9 + k] : k < 36 ? &p->main[k - 27] : NULL;
    if (dst) set_stack(dst, stack_copy(st));
}

static void window_set(Player *p, int window_id, int slot, ItemStack st) {
    if (window_id == 0) {
        ItemStack *dst = net_player_container_slot(p, slot);
        if (dst) set_stack(dst, st); else stack_free(&st);
        return;
    }
    if (window_id != g_net.window_id || slot < 0 || slot >= NET_MAX_WINDOW_SLOTS) { stack_free(&st); return; }
    window_mirror_player(p, slot, &st);
    set_stack(&g_net.window_items[slot], st);
    if (slot >= g_net.window_item_count) g_net.window_item_count = slot + 1;
}

/* ================================================================== sounds / particles / explosions */
const char *net_sound_name(int id) {
    return id >= 0 && id < SOUND_EVENT_COUNT ? SOUND_NAMES[id] : NULL;
}

static int particle_arg_count(int type) {
    if (type == PT_ITEM_CRACK) return 2;
    if (type == PT_BLOCK_CRACK || type == PT_BLOCK_DUST || type == PT_FALLING_DUST) return 1;
    return 0;
}

/* NetHandlerPlayClient.avRandomizer: one Random of its own, shared by handleParticles and handleCollectItem.
 * It must not be world.rand - drawing from that would shift the world's stream and desynchronise everything
 * else that reads it (explosion sound pitch, block animate ticks, weather). */
static JRandom g_av_randomizer;
static int g_av_seeded;
static JRandom *av_rand(void) {
    if (!g_av_seeded) { jr_seed(&g_av_randomizer, (int64_t)(net_time() * 1e9)); g_av_seeded = 1; }
    return &g_av_randomizer;
}

static void handle_particles(Game *g, PRead *r) {
    World *w = g->world;
    int type = pr_i32(r);
    int long_distance = pr_bool(r);   /* world.spawnParticle(type, ignoreRange, ...) */
    float x = pr_f32(r), y = pr_f32(r), z = pr_f32(r);
    float ox = pr_f32(r), oy = pr_f32(r), oz = pr_f32(r);
    float speed = pr_f32(r);
    int count = pr_i32(r);
    if (type < 0 || type > PT_SPIT) type = PT_BARRIER;
    int args[2] = {0, 0};
    for (int i = 0; i < particle_arg_count(type); i++) args[i] = pr_varint(r);
    if (r->err) return;
    /* [fgmisc] the server's numbers: a block's state id, an item's id */
    if (type == PT_ITEM_CRACK) args[0] = fml_item_in(args[0]);
    else if (particle_arg_count(type) == 1) args[0] = fml_state_id_in(args[0]);
    /* ITEM_CRACK carries (item id, metadata); the particle system packs them as id | damage << 16 */
    int param = type == PT_ITEM_CRACK ? (args[0] & 0xFFFF) | (args[1] << 16) : args[0];
    int ptype = type | (long_distance ? PT_FLAG_LONG_DISTANCE : 0);
    if (count == 0) {
        world_spawn_particle(w, ptype, x, y, z, (double)(speed * ox), (double)(speed * oy), (double)(speed * oz), param);
        return;
    }
    JRandom *av = av_rand();
    for (int i = 0; i < count; i++) {   /* every one of count, as vanilla (the particle manager caps the live ones) */
        double dx = jr_next_gaussian(av) * ox, dy = jr_next_gaussian(av) * oy, dz = jr_next_gaussian(av) * oz;
        double vx = jr_next_gaussian(av) * speed, vy = jr_next_gaussian(av) * speed, vz = jr_next_gaussian(av) * speed;
        world_spawn_particle(w, ptype, x + dx, y + dy, z + dz, vx, vy, vz, param);
    }
}

static void handle_explosion(Game *g, PRead *r) {
    World *w = g->world;
    float x = pr_f32(r), y = pr_f32(r), z = pr_f32(r), strength = pr_f32(r);
    int32_t n = pr_i32(r);
    int bx = (int)x, by = (int)y, bz = (int)z;
    if (n < 0 || (size_t)n * 3 > pr_remaining(r)) return;
    const uint8_t *recs = pr_ptr(r, (size_t)n * 3);
    float mx = pr_f32(r), my = pr_f32(r), mz = pr_f32(r);
    if (r->err) return;
    /* Explosion.doExplosionB(true) on the client. Its World.playSound(null, ...) plays nothing on a WorldClient -
     * the server's explosion sound arrives as SPacketSoundEffect - but the pitch is still drawn from World.rand */
    jr_next_float(&w->rand);
    jr_next_float(&w->rand);
    world_spawn_particle(w, strength >= 2.0f ? PT_EXPLOSION_HUGE : PT_EXPLOSION_LARGE, x, y, z, 1.0, 0.0, 0.0, 0);
    for (int32_t i = 0; i < n; i++) {
        int px = bx + (int8_t)recs[i * 3], py = by + (int8_t)recs[i * 3 + 1], pz = bz + (int8_t)recs[i * 3 + 2];
        /* per affected block: an explosion puff drifting outwards and a smoke particle (spawnParticles = true) */
        double d = (double)((float)px + jr_next_float(&w->rand));
        double d2 = (double)((float)py + jr_next_float(&w->rand));
        double d3 = (double)((float)pz + jr_next_float(&w->rand));
        double d4 = d - x, d5 = d2 - y, d6 = d3 - z;
        double d7 = (double)sqrtf((float)(d4 * d4 + d5 * d5 + d6 * d6));   /* MathHelper.sqrt(double) -> float */
        if (d7 > 0.0) { d4 /= d7; d5 /= d7; d6 /= d7; }
        double d8 = 0.5 / (d7 / (double)strength + 0.1);
        d8 *= (double)(jr_next_float(&w->rand) * jr_next_float(&w->rand) + 0.3f);
        d4 *= d8; d5 *= d8; d6 *= d8;
        world_spawn_particle(w, PT_EXPLOSION_NORMAL, (d + x) / 2.0, (d2 + y) / 2.0, (d3 + z) / 2.0, d4, d5, d6, 0);
        world_spawn_particle(w, PT_SMOKE_NORMAL, d, d2, d3, d4, d5, d6, 0);
        if (blk_material(world_get_state(w, px, py, pz)) != &MAT_AIR) set_block_remote(w, px, py, pz, 0);
    }
    Player *p = g->player;
    if (p) { p->e.motionX += mx; p->e.motionY += my; p->e.motionZ += mz; }
}

/* ================================================================== player list / boss bars */
static NetPlayerInfo *player_info(const uint8_t uuid[16], int create) {
    for (int i = 0; i < g_net.player_count; i++) if (!memcmp(g_net.players[i].uuid, uuid, 16)) return &g_net.players[i];
    if (!create) return NULL;
    if (g_net.player_count == g_net.player_cap) {
        g_net.player_cap = g_net.player_cap ? g_net.player_cap * 2 : 32;
        g_net.players = xrealloc(g_net.players, sizeof(NetPlayerInfo) * (size_t)g_net.player_cap);
    }
    NetPlayerInfo *pi = &g_net.players[g_net.player_count++];
    memset(pi, 0, sizeof *pi);
    memcpy(pi->uuid, uuid, 16);
    return pi;
}

static void handle_player_list(PRead *r) {
    int action = pr_varint(r);
    int n = pr_varint(r);
    for (int i = 0; i < n && !r->err; i++) {
        uint8_t uuid[16];
        pr_uuid(r, uuid);
        switch (action) {
        case 0: {
            NetPlayerInfo tmp;
            memset(&tmp, 0, sizeof tmp);
            pr_string(r, tmp.name, sizeof tmp.name, 16);
            int props = pr_varint(r);
            for (int k = 0; k < props && !r->err; k++) {
                char *pname = pr_string_alloc(r, 32767);
                char *pvalue = pr_string_alloc(r, 32767);
                char *psig = pr_bool(r) ? pr_string_alloc(r, 32767) : NULL;
                /* rendering (rnd): GameProfile "textures" -> NetworkPlayerInfo's skin, cape and elytra (skins.c) */
                if (!r->err && pname && pvalue && !strcmp(pname, "textures"))
                    skins_parse_property(pvalue, psig, uuid, tmp.tex_hash, &tmp.skin_slim);
                free(pname); free(pvalue); free(psig);
            }
            tmp.game_mode = pr_varint(r);
            tmp.ping = pr_varint(r);
            if (pr_bool(r)) {
                char *json = pr_string_alloc(r, 32767);
                char *s = net_text_format_json(json);
                snprintf(tmp.display, sizeof tmp.display, "%s", s);
                free(s); free(json);
            }
            if (r->err) return;
            NetPlayerInfo *pi = player_info(uuid, 1);
            memcpy(tmp.uuid, uuid, 16);
            *pi = tmp;
            break;
        }
        case 1: { int gm = pr_varint(r); NetPlayerInfo *pi = player_info(uuid, 0); if (pi) pi->game_mode = gm; break; }
        case 2: { int ping = pr_varint(r); NetPlayerInfo *pi = player_info(uuid, 0); if (pi) pi->ping = ping; break; }
        case 3: {
            char disp[256] = "";
            if (pr_bool(r)) {
                char *json = pr_string_alloc(r, 32767);
                char *s = net_text_format_json(json);
                snprintf(disp, sizeof disp, "%s", s);
                free(s); free(json);
            }
            NetPlayerInfo *pi = player_info(uuid, 0);
            if (pi) snprintf(pi->display, sizeof pi->display, "%s", disp);
            break;
        }
        case 4: {
            NetPlayerInfo *pi = player_info(uuid, 0);
            if (pi) {
                int idx = (int)(pi - g_net.players);
                memmove(pi, pi + 1, sizeof(NetPlayerInfo) * (size_t)(g_net.player_count - idx - 1));
                g_net.player_count--;
            }
            break;
        }
        default: return;
        }
    }
}

static void handle_boss_bar(PRead *r) {
    uint8_t uuid[16];
    pr_uuid(r, uuid);
    int op = pr_varint(r);
    NetBossBar *bar = NULL;
    for (int i = 0; i < NET_MAX_BOSS_BARS; i++) if (g_net.boss_bars[i].used && !memcmp(g_net.boss_bars[i].uuid, uuid, 16)) bar = &g_net.boss_bars[i];
    if (op == 0 && !bar) {
        for (int i = 0; i < NET_MAX_BOSS_BARS; i++) if (!g_net.boss_bars[i].used) { bar = &g_net.boss_bars[i]; break; }
        if (!bar) return;
        static unsigned boss_serial;
        memset(bar, 0, sizeof *bar);
        bar->used = 1;
        bar->serial = ++boss_serial;
        memcpy(bar->uuid, uuid, 16);
    }
    if (!bar) return;
    char *json, *s;
    switch (op) {
    case 0:
        json = pr_string_alloc(r, 32767); s = net_text_format_json(json);
        snprintf(bar->name, sizeof bar->name, "%s", s); free(s); free(json);
        bar->percent = pr_f32(r);
        bar->color = pr_varint(r);
        bar->overlay = pr_varint(r);
        bar->flags = pr_u8(r);
        break;
    case 1: bar->used = 0; break;
    case 2: bar->percent = pr_f32(r); break;
    case 3:
        json = pr_string_alloc(r, 32767); s = net_text_format_json(json);
        snprintf(bar->name, sizeof bar->name, "%s", s); free(s); free(json);
        break;
    case 4: bar->color = pr_varint(r); bar->overlay = pr_varint(r); break;
    case 5: bar->flags = pr_u8(r); break;
    default: break;
    }
}

/* ================================================================== scoreboard (Scoreboard / ScorePlayerTeam) */
/* a free entry of a mirror array (zeroed, used set), the array doubling when every entry is in use */
static void *mirror_slot(void **arr, int *cap, size_t elem) {
    char *a = *arr;
    for (int i = 0; i < *cap; i++) {
        char *e = a + (size_t)i * elem;
        if (!*(int *)e) { memset(e, 0, elem); *(int *)e = 1; return e; }   /* "used" is each struct's first field */
    }
    int old = *cap, ncap = old ? old * 2 : 16;
    a = xrealloc(a, elem * (size_t)ncap);
    memset(a + (size_t)old * elem, 0, elem * (size_t)(ncap - old));
    *arr = a;
    *cap = ncap;
    *(int *)(a + (size_t)old * elem) = 1;
    return a + (size_t)old * elem;
}
NetObjective *net_mirror_new_objective(void) { return mirror_slot((void **)&g_net.objectives, &g_net.objective_cap, sizeof(NetObjective)); }
NetScore *net_mirror_new_score(void) { return mirror_slot((void **)&g_net.scores, &g_net.score_cap, sizeof(NetScore)); }
NetTeam *net_mirror_new_team(void) {
    /* a reused entry keeps no members (team removal only clears "used") */
    for (int i = 0; i < g_net.team_cap; i++)
        if (!g_net.teams[i].used) { free(g_net.teams[i].members); g_net.teams[i].members = NULL; g_net.teams[i].member_count = g_net.teams[i].member_cap = 0; }
    return mirror_slot((void **)&g_net.teams, &g_net.team_cap, sizeof(NetTeam));
}
void net_mirror_team_add_member(NetTeam *t, const char *entry) {
    if (t->member_count == t->member_cap) {
        t->member_cap = t->member_cap ? t->member_cap * 2 : 8;
        t->members = xrealloc(t->members, sizeof t->members[0] * (size_t)t->member_cap);
    }
    snprintf(t->members[t->member_count++], sizeof t->members[0], "%s", entry);
}
void net_mirror_clear(void) {
    for (int i = 0; i < g_net.team_cap; i++) free(g_net.teams[i].members);
    free(g_net.objectives);
    free(g_net.scores);
    free(g_net.teams);
    g_net.objectives = NULL;
    g_net.scores = NULL;
    g_net.teams = NULL;
    g_net.objective_cap = g_net.score_cap = g_net.team_cap = 0;
    memset(g_net.display_slot, 0, sizeof g_net.display_slot);
}

static NetObjective *objective_find(const char *name, int create) {
    for (int i = 0; i < g_net.objective_cap; i++)
        if (g_net.objectives[i].used && !strcmp(g_net.objectives[i].name, name)) return &g_net.objectives[i];
    if (!create) return NULL;
    NetObjective *slot = net_mirror_new_objective();
    snprintf(slot->name, sizeof slot->name, "%s", name);
    return slot;
}

const NetObjective *net_display_objective(int slot) {
    if (slot < 0 || slot >= NET_DISPLAY_SLOTS || !g_net.display_slot[slot][0]) return NULL;
    return objective_find(g_net.display_slot[slot], 0);
}

static NetScore *score_find(const char *entry, const char *objective, int create) {
    for (int i = 0; i < g_net.score_cap; i++)
        if (g_net.scores[i].used && !strcmp(g_net.scores[i].entry, entry) && !strcmp(g_net.scores[i].objective, objective)) return &g_net.scores[i];
    if (!create) return NULL;
    NetScore *slot = net_mirror_new_score();
    snprintf(slot->entry, sizeof slot->entry, "%s", entry);
    snprintf(slot->objective, sizeof slot->objective, "%s", objective);
    return slot;
}

int net_score_value(const char *entry, const char *objective, int *out) {
    if (!entry || !objective) return 0;
    NetScore *s = score_find(entry, objective, 0);
    if (!s) return 0;
    if (out) *out = s->value;
    return 1;
}

/* String.compareToIgnoreCase for the ASCII range (score holders are player names / plain labels) */
static int compare_ignore_case(const char *a, const char *b) {
    for (;; a++, b++) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb || !ca) return ca - cb;
    }
}

/* Score.SCORE_COMPARATOR: ascending by value, ties by name, reversed and case-insensitive */
static int score_before(const NetScore *a, const NetScore *b) {
    if (a->value != b->value) return a->value < b->value;
    return compare_ignore_case(b->entry, a->entry) < 0;
}

/* GuiIngame.renderGameOverlay: the sidebar of the player's team colour (sidebar.team.<colour>) wins over "sidebar" */
const NetObjective *net_sidebar_objective(void) {
    /* the local player's name; "Player" in single player before any connection (commands agent: scoreboard mirror) */
    const NetTeam *t = net_team_of(g_net.username[0] ? g_net.username : "Player");
    if (t && t->color >= 0 && t->color < 16) {
        const NetObjective *o = net_display_objective(3 + t->color);
        if (o) return o;
    }
    return net_display_objective(1);
}

/* GuiIngame.renderScoreboard: getSortedScores (ascending), holders starting with '#' dropped, then - when more than
 * 15 remain - Iterables.skip(filtered, sorted.size() - 15): the skip count uses the unfiltered size (vanilla quirk) */
int net_sidebar_rows(const NetScore **rows, int max) {
    const NetObjective *o = net_sidebar_objective();
    if (!o || max <= 0) return 0;
    const NetScore **all = xmalloc(sizeof(NetScore *) * (size_t)(g_net.score_cap ? g_net.score_cap : 1) * 2);
    const NetScore **filtered = all + (g_net.score_cap ? g_net.score_cap : 1);
    int total = 0, n = 0;
    for (int i = 0; i < g_net.score_cap; i++)
        if (g_net.scores[i].used && !strcmp(g_net.scores[i].objective, o->name)) all[total++] = &g_net.scores[i];
    for (int i = 1; i < total; i++) {   /* insertion sort */
        const NetScore *k = all[i];
        int j = i - 1;
        while (j >= 0 && score_before(k, all[j])) { all[j + 1] = all[j]; j--; }
        all[j + 1] = k;
    }
    for (int i = 0; i < total; i++) if (all[i]->entry[0] != '#') filtered[n++] = all[i];
    int skip = n > 15 ? total - 15 : 0;
    if (skip > n) skip = n;
    int out = 0;
    for (int i = skip; i < n && out < max; i++) rows[out++] = filtered[i];
    free(all);
    return out;
}

static NetTeam *team_find(const char *name, int create) {
    for (int i = 0; i < g_net.team_cap; i++)
        if (g_net.teams[i].used && !strcmp(g_net.teams[i].name, name)) return &g_net.teams[i];
    if (!create) return NULL;
    NetTeam *slot = net_mirror_new_team();
    slot->color = 21;   /* TextFormatting.RESET */
    snprintf(slot->name, sizeof slot->name, "%s", name);
    return slot;
}

const NetTeam *net_team_of(const char *entry) {
    if (!entry || !entry[0]) return NULL;
    for (int i = 0; i < g_net.team_cap; i++) {
        NetTeam *t = &g_net.teams[i];
        if (!t->used) continue;
        for (int k = 0; k < t->member_count; k++) if (!strcmp(t->members[k], entry)) return t;
    }
    return NULL;
}

/* ScorePlayerTeam.formatPlayerName: the team colour is part of the prefix (CommandScoreboard sets both) */
const char *net_team_decorate(const char *entry, char *out, size_t n) {
    const NetTeam *t = net_team_of(entry);
    if (!t) snprintf(out, n, "%s", entry ? entry : "");
    else snprintf(out, n, "%s%s%s", t->prefix, entry, t->suffix);
    return out;
}

int net_below_name_text(const char *entry, char *out, size_t n) {
    const NetObjective *o = net_display_objective(2);
    int value;
    if (!o || !net_score_value(entry, o->name, &value)) return 0;
    snprintf(out, n, "%d %s", value, o->display);
    return 1;
}

/* TextComponentScore fallback (net_protocol.c) */
static const char *score_lookup(const char *entry, const char *objective) {
    static char buf[16];
    int value;
    if (!net_score_value(entry, objective, &value)) return "";
    snprintf(buf, sizeof buf, "%d", value);
    return buf;
}

static void scoreboard_clear(void) { net_mirror_clear(); }

static void handle_scoreboard_objective(PRead *r) {
    char name[65], value[128] = "", type[65] = "";
    pr_string(r, name, sizeof name, 16);
    int mode = pr_u8(r);
    if (mode == 0 || mode == 2) {
        pr_string(r, value, sizeof value, 32);
        pr_string(r, type, sizeof type, 16);
    }
    if (r->err || !name[0]) return;
    if (mode == 1) {
        NetObjective *o = objective_find(name, 0);
        if (o) o->used = 0;
        for (int i = 0; i < g_net.score_cap; i++)
            if (g_net.scores[i].used && !strcmp(g_net.scores[i].objective, name)) g_net.scores[i].used = 0;
        for (int i = 0; i < NET_DISPLAY_SLOTS; i++)
            if (!strcmp(g_net.display_slot[i], name)) g_net.display_slot[i][0] = 0;
        return;
    }
    NetObjective *o = objective_find(name, 1);
    if (!o) return;
    snprintf(o->display, sizeof o->display, "%s", value);
    o->render_type = !strcmp(type, "hearts");
}

static void handle_update_score(PRead *r) {
    char entry[161], objective[65];
    pr_string(r, entry, sizeof entry, 40);
    int action = pr_varint(r);
    pr_string(r, objective, sizeof objective, 16);
    int value = action != 1 ? pr_varint(r) : 0;
    if (r->err || !entry[0]) return;
    if (action == 1) {
        for (int i = 0; i < g_net.score_cap; i++) {
            NetScore *s = &g_net.scores[i];
            if (s->used && !strcmp(s->entry, entry) && (!objective[0] || !strcmp(s->objective, objective))) s->used = 0;
        }
        return;
    }
    NetScore *s = score_find(entry, objective, 1);
    if (s) s->value = value;
}

static void handle_display_objective(PRead *r) {
    int pos = pr_u8(r);
    char name[65];
    pr_string(r, name, sizeof name, 16);
    if (r->err || pos < 0 || pos >= NET_DISPLAY_SLOTS) return;
    snprintf(g_net.display_slot[pos], sizeof g_net.display_slot[pos], "%s", name);
}

static void team_drop_member(const char *entry) {
    for (int i = 0; i < g_net.team_cap; i++) {
        NetTeam *t = &g_net.teams[i];
        if (!t->used) continue;
        for (int k = 0; k < t->member_count; k++)
            if (!strcmp(t->members[k], entry)) {
                memmove(t->members[k], t->members[k + 1], sizeof t->members[0] * (size_t)(t->member_count - k - 1));
                t->member_count--;
                k--;
            }
    }
}

static void handle_teams(PRead *r) {
    char name[65];
    pr_string(r, name, sizeof name, 16);
    int mode = pr_u8(r);
    if (r->err || !name[0]) return;
    if (mode == 1) {
        NetTeam *t = team_find(name, 0);
        if (t) t->used = 0;
        return;
    }
    NetTeam *t = team_find(name, mode == 0);
    char display[128], prefix[64], suffix[64], vis[129], coll[129];
    int flags = 0, color = 21;
    if (mode == 0 || mode == 2) {
        pr_string(r, display, sizeof display, 32);
        pr_string(r, prefix, sizeof prefix, 16);
        pr_string(r, suffix, sizeof suffix, 16);
        flags = pr_u8(r);
        pr_string(r, vis, sizeof vis, 32);
        pr_string(r, coll, sizeof coll, 32);
        color = pr_u8(r);
        if (r->err) return;
        if (t) {
            snprintf(t->display, sizeof t->display, "%s", display);
            snprintf(t->prefix, sizeof t->prefix, "%s", prefix);
            snprintf(t->suffix, sizeof t->suffix, "%s", suffix);
            snprintf(t->visibility, sizeof t->visibility, "%s", vis);
            snprintf(t->collision, sizeof t->collision, "%s", coll);
            t->friendly_flags = flags;
            t->color = color;
        }
    }
    if (mode == 0 || mode == 3 || mode == 4) {
        int n = pr_varint(r);
        for (int i = 0; i < n && !r->err; i++) {
            char entry[161];
            pr_string(r, entry, sizeof entry, 40);
            if (r->err) return;
            if (mode == 4) { team_drop_member(entry); continue; }
            if (!t) continue;
            team_drop_member(entry);   /* Scoreboard.addPlayerToTeam removes the player from its previous team */
            net_mirror_team_add_member(t, entry);
        }
    }
}

/* ================================================================== custom payloads (SPacketCustomPayload) */
static void clear_trades(void) {
    for (int i = 0; i < NET_MAX_TRADES; i++) {
        stack_free(&g_net.trades[i].buy);
        stack_free(&g_net.trades[i].buy2);
        stack_free(&g_net.trades[i].sell);
    }
    g_net.trade_count = 0;
    g_net.trade_window = 0;
}

/* MerchantRecipeList.readFromBuf */
static void handle_trade_list(Game *g, PRead *r) {
    int window = pr_i32(r);
    int n = pr_u8(r);
    NetTrade tmp[NET_MAX_TRADES];
    memset(tmp, 0, sizeof tmp);
    int count = 0;
    for (int i = 0; i < n && !r->err; i++) {
        ItemStack buy = pr_slot(r), sell = pr_slot(r), buy2 = stack_make(0, 0, 0);
        if (pr_bool(r)) buy2 = pr_slot(r);
        int disabled = pr_bool(r), uses = pr_i32(r), max_uses = pr_i32(r);
        if (r->err || count >= NET_MAX_TRADES) {
            stack_free(&buy); stack_free(&sell); stack_free(&buy2);
            continue;
        }
        tmp[count].buy = buy; tmp[count].sell = sell; tmp[count].buy2 = buy2;
        tmp[count].disabled = disabled; tmp[count].uses = uses; tmp[count].max_uses = max_uses;
        count++;
    }
    if (r->err) {
        for (int i = 0; i < count; i++) { stack_free(&tmp[i].buy); stack_free(&tmp[i].buy2); stack_free(&tmp[i].sell); }
        return;
    }
    clear_trades();
    memcpy(g_net.trades, tmp, sizeof tmp);
    g_net.trade_count = count;
    g_net.trade_window = window;
    g_net.trade_serial++;
    if (g_net_hooks.trade_list) g_net_hooks.trade_list(g, window);
}

/* ------------------------------------------------------------------ SPacketResourcePackSend
 * NetHandlerPlayClient.handleResourcePack / validateResourcePackUrl / createDownloadCallback.  The pack a server
 * sends stacks above the selected ones (assets_set_server_pack); level:// packs come out of the save folder, and
 * http(s) packs are downloaded as ResourcePackRepository.downloadResourcePack does it: into
 * <gamedir>/server-resource-packs/<sha1 of the URL>, kept and reused when its SHA-1 matches the hash the server
 * sent, with the ten newest files kept, through HttpUtil.downloadResourcePack (net_http.c) on a thread of its own
 * behind a GuiScreenWorking. */
static char g_rp_url[1024], g_rp_hash[64];
/* Minecraft.scheduleResourcesRefresh: the refresh runs from the game loop's scheduled tasks (net_poll), so one
 * asked for while the game is shutting down (leaving the world on the way out) never runs */
static int g_rp_refresh_pending;
static int g_resource_mode = NET_RESOURCE_PROMPT;

void net_set_server_resource_mode(int mode) { g_resource_mode = mode; }

static void rp_status(int status) {   /* CPacketResourcePackStatus.Action */
    Buf b = {0};
    pw_varint(&b, status);
    send_packet(CP_RESOURCE_PACK_STATUS, &b);
}

/* URLDecoder.decode of the part after "level://" */
static void url_decode(const char *s, char *out, size_t n) {
    size_t k = 0;
    for (size_t i = 0; s[i] && k + 1 < n; i++) {
        if (s[i] == '%' && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            char hex[3] = {s[i + 1], s[i + 2], 0};
            out[k++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else if (s[i] == '+') out[k++] = ' ';
        else out[k++] = s[i];
    }
    out[k] = 0;
}

/* validateResourcePackUrl: http / https / level only, and a level URL may not walk out of saves/ */
static int rp_url_valid(const char *url) {
    int level = !strncmp(url, "level://", 8);
    if (!level && strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return 0;
    if (level) {
        size_t l = strlen(url);
        if (strstr(url, "..")) return 0;
        if (l < 14 || strcmp(url + l - 14, "/resources.zip")) return 0;
    }
    return 1;
}

/* ACCEPTED, then the download callback's SUCCESSFULLY_LOADED / FAILED_DOWNLOAD */
static void rp_apply(Game *g, const char *path) {
    rp_status(3);
    if (assets_set_server_pack(path)) {
        log_info("resource pack: applied %s", path);
        g_rp_refresh_pending = 1;
        rp_status(0);
    } else {
        log_warn("resource pack: %s could not be read", path);
        rp_status(2);
    }
}

/* ---- ResourcePackRepository.downloadResourcePack ---- */
typedef struct {
    NetMutex *lock;
    char url[1024], path[1400], hash[64];
    char username[17];
    /* the I18n.format texts, looked up on the game thread before the download starts */
    char tr_title[160], tr_requesting[160], tr_progress[160];
    /* GuiScreenWorking's IProgressUpdate state, written by the download thread */
    char title[160], stage[200];
    int progress, done_working;
    int64_t length;            /* HttpUtil's f1: the Content-Length as a float, -1 without one */
    volatile int cancel;       /* Future.cancel(true): the thread is interrupted */
    volatile int finished;     /* the Runnable returned; the callbacks run on the next tick */
    int ok;
    char err[600];
} RpDownload;

static RpDownload *g_rp_dl;
static NetThread *g_rp_thread;

static void rp_progress_set(RpDownload *d, const char *title, const char *stage, int progress) {
    net_mutex_lock(d->lock);
    if (title) snprintf(d->title, sizeof d->title, "%s", title);
    if (stage) snprintf(d->stage, sizeof d->stage, "%s", stage);
    d->progress = progress;
    net_mutex_unlock(d->lock);
}

/* I18n.format("resourcepack.progress", mb): the translation's one %s (or %1$s) filled in */
static const char *rp_format_progress(const RpDownload *d, const char *mb) {
    static char out[200];
    const char *t = d->tr_progress;
    const char *p = strstr(t, "%1$s");
    size_t skip = 4;
    if (!p) { p = strstr(t, "%s"); skip = 2; }
    if (!p) { snprintf(out, sizeof out, "%s", t); return out; }
    snprintf(out, sizeof out, "%.*s%s%s", (int)(p - t), t, mb, p + skip);
    return out;
}

static void rp_http_progress(void *ctx, int what, int64_t value) {
    RpDownload *d = ctx;
    if (what == NET_HTTP_LENGTH) {
        /* displayLoadingString(I18n.format("resourcepack.progress", String.format("%.2f", f1 / 1000 / 1000))) */
        d->length = value;
        char mb[32], stage[200];
        snprintf(mb, sizeof mb, "%.2f", (double)((float)value / 1000.0f / 1000.0f));
        snprintf(stage, sizeof stage, "%s", rp_format_progress(d, mb));
        rp_progress_set(d, NULL, stage, 0);
    } else {
        /* setLoadingProgress((int)(f / f1 * 100.0F)) */
        float f = (float)value, f1 = (float)d->length;
        net_mutex_lock(d->lock);
        d->progress = (int)(f / f1 * 100.0f);
        net_mutex_unlock(d->lock);
    }
}

/* HttpUtil.downloadResourcePack's Runnable */
static void rp_download_main(void *arg) {
    RpDownload *d = arg;
    rp_progress_set(d, d->tr_title, "Working...", 0);
    rp_progress_set(d, NULL, d->tr_requesting, 0);
    /* getDownloadHeaders: a HashMap, set on the connection in its iteration order, one progress step each */
    const char *keys[3] = {"X-Minecraft-Username", "X-Minecraft-UUID", "X-Minecraft-Version"};
    const char *vals[3] = {d->username, d->username, "1.12.2"};   /* Session.getPlayerID: --uuid, else the name */
    int32_t h[3];
    int perm[3];
    for (int i = 0; i < 3; i++) h[i] = java_string_hash(keys[i]);
    java_hashmap_order(h, 3, perm);
    const char *hdr[6];
    for (int i = 0; i < 3; i++) {
        hdr[2 * i] = keys[perm[i]];
        hdr[2 * i + 1] = vals[perm[i]];
        net_mutex_lock(d->lock);
        d->progress = (int)((float)(i + 1) / 3.0f * 100.0f);
        net_mutex_unlock(d->lock);
    }
    char err[600] = "";
    int ok = net_http_download(d->url, hdr, 3, d->path, 0x3200000, rp_http_progress, d, &d->cancel, err, sizeof err);
    if (!ok) {
        /* the catch (Throwable): printStackTrace, the error stream's text, setDoneWorking - and the future still
         * completes normally */
        if (!strcmp(err, "INTERRUPTED")) log_warn("INTERRUPTED");
        else log_warn("%s", err);
    }
    net_mutex_lock(d->lock);
    d->ok = ok;
    snprintf(d->err, sizeof d->err, "%s", err);
    d->done_working = 1;
    net_mutex_unlock(d->lock);
    d->finished = 1;
}

static void sha1_hex(const uint8_t *p, size_t n, char out[41]) {
    uint8_t dg[20];
    sha1(p, n, dg);
    for (int i = 0; i < 20; i++) snprintf(out + i * 2, 3, "%02x", dg[i]);
}

/* ResourcePackRepository.checkHash */
static int rp_check_hash(const char *want, const char *path) {
    size_t len = 0;
    uint8_t *data = file_read(path, &len);
    if (!data) { log_warn("File %s couldn't be hashed.", path); return 0; }
    char got[41];
    sha1_hex(data, len, got);
    free(data);
    if (!want[0]) { log_info("Found file %s without verification hash", path); return 1; }
    char lw[64];
    size_t k = 0;
    for (; want[k] && k + 1 < sizeof lw; k++) lw[k] = (char)tolower((unsigned char)want[k]);
    lw[k] = 0;
    if (!strcmp(got, lw)) { log_info("Found file %s matching requested hash %s", path, want); return 1; }
    log_warn("File %s had wrong hash (expected %s, found %s).", path, want, got);
    return 0;
}

/* ResourcePackRepository.setServerResourcePack: validatePack, then scheduleResourcesRefresh */
static int rp_set_server_pack(Game *g, const char *path) {
    if (!assets_set_server_pack(path)) {
        log_warn("Server resourcepack is invalid, ignoring it");
        return 0;
    }
    log_info("resource pack: applied %s", path);
    g_rp_refresh_pending = 1;
    return 1;
}

/* deleteOldServerResourcesPacks: everything but the ten most recently modified files */
typedef struct { char name[300]; double mtime; } RpOld;
static RpOld *g_rp_old;
static int g_rp_old_n, g_rp_old_cap;
static void rp_old_visit(void *ctx, const char *name, int is_dir) {
    (void)ctx;
    if (is_dir) return;
    if (g_rp_old_n == g_rp_old_cap) {
        g_rp_old_cap = g_rp_old_cap ? g_rp_old_cap * 2 : 32;
        g_rp_old = xrealloc(g_rp_old, sizeof(RpOld) * (size_t)g_rp_old_cap);
    }
    snprintf(g_rp_old[g_rp_old_n].name, sizeof g_rp_old[0].name, "%s", name);
    g_rp_old_n++;
}
static int rp_old_cmp(const void *a, const void *b) {
    double x = ((const RpOld *)a)->mtime, y = ((const RpOld *)b)->mtime;
    return x < y ? 1 : x > y ? -1 : 0;     /* LASTMODIFIED_REVERSE: newest first */
}
static void rp_delete_old(const char *dir) {
    g_rp_old_n = 0;
    dir_list(dir, rp_old_visit, NULL);
    for (int i = 0; i < g_rp_old_n; i++) {
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", dir, g_rp_old[i].name);
        g_rp_old[i].mtime = file_mtime(p);
    }
    if (g_rp_old_n > 1) qsort(g_rp_old, (size_t)g_rp_old_n, sizeof(RpOld), rp_old_cmp);
    for (int i = 10; i < g_rp_old_n; i++) {
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", dir, g_rp_old[i].name);
        log_info("Deleting old server resource pack %s", g_rp_old[i].name);
        remove(p);
    }
}

/* ResourcePackRepository.clearResourcePack: the download in progress is cancelled (its future fails: the file goes
 * and FAILED_DOWNLOAD is answered, if anybody is still listening), and the server pack, if any, is dropped */
static void rp_cancel_download(int answer) {
    if (!g_rp_dl) return;
    g_rp_dl->cancel = 1;
    if (g_rp_thread) { net_thread_join(g_rp_thread); g_rp_thread = NULL; }
    remove(g_rp_dl->path);
    if (answer) rp_status(2);
    net_mutex_free(g_rp_dl->lock);
    free(g_rp_dl);
    g_rp_dl = NULL;
}

static void rp_clear(Game *g, int answer) {
    (void)g;
    rp_cancel_download(answer);
    if (assets_server_pack()) {
        assets_clear_server_pack();
        g_rp_refresh_pending = 1;
    }
}

static void rp_download(Game *g, const char *url, const char *hash) {
    if (!g) g = g_net.game;
    rp_status(3);                                  /* ACCEPTED, before downloadResourcePack is called */
    char dir[1300], name[41];
    snprintf(dir, sizeof dir, "%s/server-resource-packs", assets_game_dir());
    dir_create_all(dir);
    sha1_hex((const uint8_t *)url, strlen(url), name);
    /* the hash only counts when it is 40 hex digits (SHA1.matcher(hash).matches()) */
    int hash_ok = strlen(hash) == 40;
    for (int i = 0; hash_ok && hash[i]; i++) if (!isxdigit((unsigned char)hash[i])) hash_ok = 0;
    const char *want = hash_ok ? hash : "";
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    rp_clear(g, 1);
    if (file_exists(path)) {
        if (rp_check_hash(want, path)) {
            /* the existing file: setServerResourcePack's future decides the answer */
            rp_status(rp_set_server_pack(g, path) ? 0 : 2);
            return;
        }
        log_warn("Deleting file %s", path);
        remove(path);
    }
    rp_delete_old(dir);
    RpDownload *d = xcalloc(1, sizeof *d);
    d->lock = net_mutex_new();
    snprintf(d->url, sizeof d->url, "%s", url);
    snprintf(d->path, sizeof d->path, "%s", path);
    snprintf(d->hash, sizeof d->hash, "%s", want);
    snprintf(d->username, sizeof d->username, "%s", g_net.username[0] ? g_net.username : "Player");
    snprintf(d->title, sizeof d->title, "%s", "");
    snprintf(d->tr_title, sizeof d->tr_title, "%s", tr("resourcepack.downloading", "Downloading Resource Pack"));
    snprintf(d->tr_requesting, sizeof d->tr_requesting, "%s", tr("resourcepack.requesting", "Making Request..."));
    snprintf(d->tr_progress, sizeof d->tr_progress, "%s", tr("resourcepack.progress", "Downloading file (%s MB)..."));
    g_rp_dl = d;
    if (g && g_net_hooks.resource_pack_working) g_net_hooks.resource_pack_working(g);   /* GuiScreenWorking */
    g_rp_thread = net_thread_start(rp_download_main, d);
}

/* the download's callbacks, on the game thread once the Runnable has returned: ResourcePackRepository's own
 * (checkHash, then setServerResourcePack or delete the file) and createDownloadCallback's - which answers
 * SUCCESSFULLY_LOADED whenever the Runnable returned, because HttpUtil catches its own exceptions */
static void rp_download_poll(Game *g) {
    if (!g_rp_dl || !g_rp_dl->finished) return;
    RpDownload *d = g_rp_dl;
    if (g_rp_thread) { net_thread_join(g_rp_thread); g_rp_thread = NULL; }
    g_rp_dl = NULL;
    if (rp_check_hash(d->hash, d->path)) rp_set_server_pack(g, d->path);
    else { log_warn("Deleting file %s", d->path); remove(d->path); }
    rp_status(0);
    net_mutex_free(d->lock);
    free(d);
}

/* GuiScreenWorking.drawScreen's state: 0 when no download is running (the screen closes) */
int net_resource_pack_working(char *title, size_t tn, char *stage, size_t sn, int *progress) {
    RpDownload *d = g_rp_dl;
    if (!d) return 0;
    net_mutex_lock(d->lock);
    int done = d->done_working;
    snprintf(title, tn, "%s", d->title);
    snprintf(stage, sn, "%s", d->stage);
    *progress = d->progress;
    net_mutex_unlock(d->lock);
    return !done;
}

static void handle_resource_pack(Game *g, const char *url, const char *hash) {
    if (!rp_url_valid(url)) { rp_status(2); return; }
    if (!strncmp(url, "level://", 8)) {
        char rel[1024], path[1400];
        url_decode(url + 8, rel, sizeof rel);
        snprintf(path, sizeof path, "%s/saves/%s", assets_game_dir(), rel);
        if (file_exists(path)) rp_apply(g, path);
        else rp_status(2);
        return;
    }
    snprintf(g_rp_url, sizeof g_rp_url, "%s", url);
    snprintf(g_rp_hash, sizeof g_rp_hash, "%s", hash);
    if (g_resource_mode == NET_RESOURCE_ENABLED) rp_download(g, url, hash);
    else if (g_resource_mode == NET_RESOURCE_PROMPT && g_net_hooks.resource_pack_prompt) g_net_hooks.resource_pack_prompt(g);
    else rp_status(1);   /* DISABLED, or PROMPT with no screen to ask on (headless) */
}

void net_resource_pack_confirm(int accept) {
    g_resource_mode = accept ? NET_RESOURCE_ENABLED : NET_RESOURCE_DISABLED;
    if (accept) rp_download(NULL, g_rp_url, g_rp_hash);
    else rp_status(1);
}

/* PathPoint.createFromBuffer: x, y, z, distanceFromOrigin, cost, costMalus, visited, nodeType's ordinal,
 * distanceToTarget (33 bytes) */
static int read_path_point(PRead *r, NetPathPoint *pt) {
    pt->x = pr_i32(r);
    pt->y = pr_i32(r);
    pt->z = pr_i32(r);
    (void)pr_f32(r);
    (void)pr_f32(r);
    pt->cost_malus = pr_f32(r);
    (void)pr_bool(r);
    pt->node_type = pr_i32(r);
    (void)pr_f32(r);
    if (r->err) return 0;
    if (pt->node_type < 0 || pt->node_type > 16) { r->err = 1; return 0; }   /* PathNodeType.values()[n] throws */
    return 1;
}

static int read_path_points(PRead *r, NetPathPoint **out, int *n) {
    int32_t count = pr_i32(r);
    if (r->err || count < 0 || (size_t)count > pr_remaining(r) / 33) { r->err = 1; return 0; }   /* new PathPoint[n] */
    *out = count ? xcalloc((size_t)count, sizeof **out) : NULL;
    *n = count;
    for (int i = 0; i < count; i++) if (!read_path_point(r, &(*out)[i])) return 0;
    return 1;
}

/* Path.read: currentPathIndex, the target, then points, openSet and closedSet, each a count and its PathPoints */
static int read_debug_path(PRead *r, NetDebugPath *p) {
    p->index = pr_i32(r);
    if (r->err || !read_path_point(r, &p->target)) return 0;
    return read_path_points(r, &p->pts, &p->npts) && read_path_points(r, &p->open, &p->nopen) &&
           read_path_points(r, &p->closed, &p->nclosed);
}

/* portal.h: SC|portal's reader (portal_init sets it at start-up; NULL in a program without portal.c) */
void (*g_portal_payload_hook)(const uint8_t *data, size_t len);

int g_net_quiet_world_change;
unsigned g_net_join_serial;

static void handle_custom_payload(Game *g, PRead *r) {
    char channel[32];
    pr_string(r, channel, sizeof channel, 20);
    if (r->err) return;
    if (fml_client_payload(g, channel, r->data + r->pos, r->len - r->pos)) {
        /* [fgmisc] FML's handshake (FML|HS) and the server's channel list (REGISTER) */
    } else if (g_mods_channel_client_hook && g_mods_channel_client_hook(channel, r->data + r->pos, r->len - r->pos)) {
        /* a mod's own channel (Forge's NetworkRegistry, sc.net.channel) */
    } else if (!strcmp(channel, "MC|Brand")) {
        pr_string(r, g_net.server_brand, sizeof g_net.server_brand, 32767);
    } else if (!strcmp(channel, "MC|TrList")) {
        handle_trade_list(g, r);
    } else if (!strcmp(channel, "MC|BOpen")) {
        /* the server confirmed a right click with a written book (ItemWrittenBook.onItemRightClick) */
        int hand = pr_varint(r);
        Player *p = g->player;
        if (r->err || !p || hand < 0 || hand > 1) return;
        const ItemStack *held = hand == 1 ? &p->offhand : &p->main[p->current_item];
        if (held->id != 387 || held->count <= 0) return;   /* Items.WRITTEN_BOOK */
        g_net.books_opened++;
        if (g_net_hooks.open_book) g_net_hooks.open_book(g, hand);
    } else if (!strcmp(channel, "SC|portal")) {
        /* portal.h: the server's portals of this world (a SlopCraft server with a mod that makes them) */
        if (g_portal_payload_hook) g_portal_payload_hook(r->data + r->pos, r->len - r->pos);
        else g_net.payloads_ignored++;
    } else if (!strcmp(channel, "SC|ptravel")) {
        /* portal.h: the SPacketRespawn that follows is a walk through a portal into another dimension - the world
         * changes without the "Downloading terrain" screen (gui_multiplayer.c) */
        g_net_quiet_world_change = 1;
    } else if (!strcmp(channel, "SC|net")) {
        /* a mod's message (sc.net) */
        if (g_mods_net_client_hook) g_mods_net_client_hook(r->data + r->pos, r->len - r->pos);
    } else if (!strcmp(channel, "FML")) {
        /* FMLMessage, discriminator first; 1 is OpenGui: window id, mod id, the mod's gui id, x, y, z. It stands
         * in for SPacketOpenWindow, and the window's contents follow as SPacketWindowItems. */
        int disc = pr_u8(r);
        if (r->err || disc != 1) { g_net.payloads_ignored++; return; }
        int window = pr_i32(r);
        char mod[128];
        pr_string(r, mod, sizeof mod, 32767);
        int gui = pr_i32(r), x = pr_i32(r), y = pr_i32(r), z = pr_i32(r);
        if (r->err) return;
        clear_window();
        g_net.window_id = window;
        snprintf(g_net.window_type, sizeof g_net.window_type, "forge:%s", mod);
        if (g_net_forge_open_gui) g_net_forge_open_gui(g, window, mod, gui, x, y, z);
    } else if (!strcmp(channel, "MC|StopSound")) {
        char category[64] = "", sound[257] = "";
        pr_string(r, category, sizeof category, 32767);
        pr_string(r, sound, sizeof sound, 256);
        if (!r->err && g_net_hooks.stop_sound) g_net_hooks.stop_sound(g, category, sound);
    } else if (!strcmp(channel, "MC|DebugPath")) {
        /* readInt entity id, readFloat, Path.read: no vanilla server sends it, the client draws it only when its
         * DebugRenderer's pathfinding view is on (render_world.c) - and reads it regardless */
        int id = pr_i32(r);
        float maxd = pr_f32(r);
        NetDebugPath path;
        memset(&path, 0, sizeof path);
        if (read_debug_path(r, &path) && g_net_hooks.debug_path) g_net_hooks.debug_path(g, id, maxd, &path);
        free(path.pts);
        free(path.open);
        free(path.closed);
    } else if (!strcmp(channel, "MC|DebugNeighborsUpdate")) {
        /* NetHandlerPlayClient's branch for it, unreachable as vanilla's is: the name is 23 characters and the
         * channel is read with readString(20), so such a packet fails to decode before it gets here */
        int64_t t = pr_varlong(r);
        int x, y, z;
        pr_position(r, &x, &y, &z);
        if (!r->err && g_net_hooks.debug_neighbor_update) g_net_hooks.debug_neighbor_update(g, t, x, y, z);
    } else {
        /* unknown channel (mods, ...): PacketBuffer is released without reading it */
        g_net.payloads_ignored++;
    }
}

/* ================================================================== entities (NET_ENTITIES) */
#ifdef NET_ENTITIES
static int skip_metadata_value(PRead *r, int type) {
    switch (type) {
    case 0: case 6: pr_u8(r); break;
    case 1: case 10: case 12: pr_varint(r); break;
    case 2: pr_f32(r); break;
    case 3: case 4: free(pr_string_alloc(r, 32767)); break;
    case 5: { ItemStack s = pr_slot(r); stack_free(&s); break; }
    case 7: pr_f32(r); pr_f32(r); pr_f32(r); break;
    case 8: pr_i64(r); break;
    case 9: if (pr_bool(r)) pr_i64(r); break;
    case 11: if (pr_bool(r)) pr_ptr(r, 16); break;
    case 13: nbt_free(pr_nbt(r)); break;
    default: r->err = 1; return 0;
    }
    return !r->err;
}

static void read_metadata(PRead *r, Entity *e) {
    for (;;) {
        int index = pr_u8(r);
        if (r->err || index == 255) return;
        int type = pr_varint(r);
        size_t start = r->pos;
        if (!skip_metadata_value(r, type)) return;
        if (e) entity_apply_metadata(e, index, type, r->data + start, r->pos - start);
    }
}

static Entity *net_entity(Game *g, int id) {
    if (g->player && g->player->e.id == id) return &g->player->e;
    return world_entity_by_id(g->world, id);
}

/* WorldClient.addEntityToWorld + EntityTracker.updateServerPosition */
static void add_network_entity(Game *g, Entity *e, int id, double x, double y, double z, float yaw, float pitch) {
    if (!e) return;
    entity_set_location_and_angles(e, x, y, z, yaw, pitch);
    world_add_entity_id(g->world, e, id);   /* the server's id (keeps the world's id index consistent) */
    entity_net_set_server_pos(e, x, y, z);
}

/* EntityOtherPlayerMP's GameProfile: handleSpawnPlayer takes it from the player list entry of the UUID at spawn time
 * and keeps it for the entity's life (EntityPlayer.getName) */
typedef struct { int entity_id; char name[17]; int sleeping, bed_x, bed_y, bed_z; } ProfileName;
static ProfileName *g_profile_names;
static int g_profile_name_count, g_profile_name_cap;

static void profile_name_set(int entity_id, const char *name) {
    for (int i = 0; i < g_profile_name_count; i++)
        if (g_profile_names[i].entity_id == entity_id) { snprintf(g_profile_names[i].name, 17, "%s", name); return; }
    if (g_profile_name_count == g_profile_name_cap) {
        g_profile_name_cap = g_profile_name_cap ? g_profile_name_cap * 2 : 16;
        g_profile_names = xrealloc(g_profile_names, sizeof(ProfileName) * (size_t)g_profile_name_cap);
    }
    memset(&g_profile_names[g_profile_name_count], 0, sizeof g_profile_names[0]);
    g_profile_names[g_profile_name_count].entity_id = entity_id;
    snprintf(g_profile_names[g_profile_name_count].name, 17, "%s", name);
    g_profile_name_count++;
}

static void profile_names_clear(void) { g_profile_name_count = 0; }

static void profile_name_drop(int entity_id) {
    for (int i = 0; i < g_profile_name_count; i++)
        if (g_profile_names[i].entity_id == entity_id) { g_profile_names[i] = g_profile_names[--g_profile_name_count]; return; }
}

static ProfileName *profile_of(int entity_id) {
    for (int i = 0; i < g_profile_name_count; i++) if (g_profile_names[i].entity_id == entity_id) return &g_profile_names[i];
    return NULL;
}

/* EntityPlayer.isPlayerSleeping / bedLocation of another player (EntityOtherPlayerMP), from SPacketUseBed until the
 * wake-up animation: 1 when it is lying in the bed at *x, *y, *z */
int net_player_entity_bed(const Entity *e, int *x, int *y, int *z) {
    if (!e || e->kind != ENT_PLAYER || e->player) return 0;
    ProfileName *pn = profile_of(e->id);
    if (!pn || !pn->sleeping) return 0;
    if (x) *x = pn->bed_x;
    if (y) *y = pn->bed_y;
    if (z) *z = pn->bed_z;
    return 1;
}

const char *net_player_entity_name(const Entity *e) {
    if (!e || e->kind != ENT_PLAYER) return NULL;
    if (e->player) return g_net.username[0] ? g_net.username : "Player";   /* the session's own profile */
    for (int i = 0; i < g_profile_name_count; i++)
        if (g_profile_names[i].entity_id == e->id) return g_profile_names[i].name;
    return "Player";
}

static void remove_network_entity(Game *g, int id) {
    Entity *e = world_entity_by_id(g->world, id);
    if (!e || (g->player && e == &g->player->e)) return;
    if (e->kind == ENT_PLAYER) profile_name_drop(id);
    /* EntityFishHook.setDead: angler.fishEntity = null */
    Entity *angler = world_entity_by_id(g->world, entity_get_int(e, "fishing_hook.owner_id", 0));
    if (angler && angler->kind == ENT_PLAYER && angler->player && angler->player->fishing_hook == e) angler->player->fishing_hook = NULL;
    world_remove_entity_ptr(g->world, e);
    entity_free(e);
}

/* NetHandlerPlayClient.handleSpawnObject: object type (+ data for minecarts) -> entity registry name */
static const char *object_entity_name(int type, int data) {
    static const char *const MINECARTS[7] = {"minecraft:minecart", "minecraft:chest_minecart", "minecraft:furnace_minecart",
        "minecraft:tnt_minecart", "minecraft:spawner_minecart", "minecraft:hopper_minecart", "minecraft:commandblock_minecart"};
    switch (type) {
    case 1: return "minecraft:boat";
    case 2: return "minecraft:item";
    case 3: return "minecraft:area_effect_cloud";
    case 10: return data >= 0 && data < 7 ? MINECARTS[data] : MINECARTS[0];
    case 50: return "minecraft:tnt";
    case 51: return "minecraft:ender_crystal";
    case 60: return "minecraft:arrow";
    case 61: return "minecraft:snowball";
    case 62: return "minecraft:egg";
    case 63: return "minecraft:fireball";
    case 64: return "minecraft:small_fireball";
    case 65: return "minecraft:ender_pearl";
    case 66: return "minecraft:wither_skull";
    case 67: return "minecraft:shulker_bullet";
    case 68: return "minecraft:llama_spit";
    case 70: return "minecraft:falling_block";
    case 71: return "minecraft:item_frame";
    case 72: return "minecraft:eye_of_ender_signal";
    case 73: return "minecraft:potion";
    case 75: return "minecraft:xp_bottle";
    case 76: return "minecraft:fireworks_rocket";
    case 77: return "minecraft:leash_knot";
    case 78: return "minecraft:armor_stand";
    case 79: return "minecraft:evocation_fangs";
    case 90: return "minecraft:fishing_bobber";
    case 91: return "minecraft:spectral_arrow";
    case 93: return "minecraft:dragon_fireball";
    default: return NULL;
    }
}

/* ParticleEmitter (EffectRenderer.emitParticleAtEntity): 16 tries inside a sphere around the middle of the entity,
 * each particle moving outwards and slightly up; once from the constructor and then on the next two particle ticks */
static struct { int entity, type, age; } g_emitters[32];

static void emit_once(Game *g, int i) {
    World *w = g->world;
    Entity *e = w ? net_entity(g, g_emitters[i].entity) : NULL;
    if (!e) { g_emitters[i].age = 0; return; }
    for (int k = 0; k < 16; k++) {
        double d0 = jr_next_float(&w->rand) * 2.0f - 1.0f, d1 = jr_next_float(&w->rand) * 2.0f - 1.0f;
        double d2 = jr_next_float(&w->rand) * 2.0f - 1.0f;
        if (d0 * d0 + d1 * d1 + d2 * d2 > 1.0) continue;
        double x = e->posX + d0 * (double)e->width / 4.0;
        double y = e->bb.minY + (double)(e->height / 2.0f) + d1 * (double)e->height / 4.0;
        double z = e->posZ + d2 * (double)e->width / 4.0;
        world_spawn_particle(w, g_emitters[i].type, x, y, z, d0, d1 + 0.2, d2, 0);
    }
    g_emitters[i].age--;
}

static void add_emitter(Game *g, int entity_id, int type) {
    for (int i = 0; i < 32; i++)
        if (g_emitters[i].age <= 0) {
            g_emitters[i].entity = entity_id; g_emitters[i].type = type; g_emitters[i].age = 3;
            emit_once(g, i);
            return;
        }
}

static void tick_emitters(Game *g) {
    for (int i = 0; i < 32; i++) if (g_emitters[i].age > 0) emit_once(g, i);
}

static int handle_entity_packet(Game *g, int id, PRead *r) {
    World *w = g->world;
    switch (id) {
    case SP_SPAWN_OBJECT: {
        int eid = pr_varint(r);
        uint8_t uuid[16]; pr_uuid(r, uuid);
        int type = pr_i8(r);
        double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
        float pitch = pr_i8(r) * 360 / 256.0f, yaw = pr_i8(r) * 360 / 256.0f;
        int data = pr_i32(r);
        int vx = pr_i16(r), vy = pr_i16(r), vz = pr_i16(r);
        if (r->err) return 1;
        remove_network_entity(g, eid);
        /* handleSpawnObject(90): an EntityFishHook only for an angler this client knows, which it becomes the
         * fishEntity of */
        Entity *angler = type == 90 ? world_entity_by_id(w, data) : NULL;
        if (type == 90 && (!angler || angler->kind != ENT_PLAYER || !angler->player)) return 1;
        const char *name = object_entity_name(type, data);
        Entity *e = name ? entity_create_by_name(w, name) : NULL;
        if (!e) return 1;
        if (angler) {
            entity_set_int(e, "fishing_hook.owner_id", angler->id);
            angler->player->fishing_hook = e;
        }
        if (type == 70) { data = fml_state_id_in(data); e->fallTile = block_state_from_legacy(data & 4095, (data >> 12) & 15); }
        add_network_entity(g, e, eid, x, y, z, yaw, pitch);
        /* new EntityLargeFireball / EntitySmallFireball / EntityWitherSkull / EntityDragonFireball(world, x, y, z,
         * speedX / 8000, ...): the speed fields carry the fireball's acceleration */
        if (type == 63 || type == 64 || type == 66 || type == 93) projectile_fireball_set_acceleration(e, vx / 8000.0, vy / 8000.0, vz / 8000.0);
        if (type == 71 || type == 77) {
            /* EntityItemFrame (data = horizontal facing) / EntityLeashKnot: placed on their block */
            entity_net_init_hanging(e, (int)floor(x), (int)floor(y), (int)floor(z), type == 71 ? data : 0, NULL);
            data = 0;
        }
        if (type == 90 || type == 63 || type == 64 || type == 66 || type == 67 || type == 70 || type == 73 || type == 75 || type == 93)
            data = 0;   /* handleSpawnObject clears the data of these types before its velocity check */
        if (data > 0 || type == 68) { e->motionX = vx / 8000.0; e->motionY = vy / 8000.0; e->motionZ = vz / 8000.0; }
        if (type == 68)   /* new EntityLlamaSpit(world, x, y, z, speed / 8000): seven SPIT puffs fanning out from the mouth */
            for (int i = 0; i < 7; i++) {
                double d7 = 0.4 + 0.1 * (double)i;
                world_spawn_particle(w, PT_SPIT, x, y, z, vx / 8000.0 * d7, vy / 8000.0, vz / 8000.0 * d7, 0);
            }
        return 1;
    }
    case SP_SPAWN_XP_ORB: {
        int eid = pr_varint(r);
        double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
        int value = pr_i16(r);
        if (r->err) return 1;
        remove_network_entity(g, eid);
        Entity *e = entity_create_by_name(w, "minecraft:xp_orb");
        if (e) entity_set_size(e, 0.5f, 0.5f);   /* new EntityXPOrb(world, x, y, z, value): 0.5 x 0.5 */
        add_network_entity(g, e, eid, x, y, z, 0, 0);
        entity_set_int(e, "xp_orb.value", value);
        return 1;
    }
    case SP_SPAWN_GLOBAL_ENTITY: {
        int eid = pr_varint(r);
        int type = pr_i8(r);
        double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
        if (r->err || type != 1) return 1;
        remove_network_entity(g, eid);
        Entity *e = entity_create_by_name(w, "minecraft:lightning_bolt");
        if (!e) return 1;
        add_network_entity(g, e, eid, x, y, z, 0, 0);
        /* EntityLightningBolt on the client: the flash / thunder only, fire and damage are server-side */
        entity_set_int(e, "lightning.effect_only", 1);
        entity_set_int(e, "lightning.state", 2);
        entity_set_int(e, "lightning.living_time", jr_next_int_n(&w->rand, 3) + 1);
        entity_set_int(e, "lightning.seed", jr_next_int(&w->rand));
        return 1;
    }
    case SP_SPAWN_MOB: {
        int eid = pr_varint(r);
        uint8_t uuid[16]; pr_uuid(r, uuid);
        int type = pr_varint(r);
        double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
        float yaw = pr_i8(r) * 360 / 256.0f, pitch = pr_i8(r) * 360 / 256.0f, head = pr_i8(r) * 360 / 256.0f;
        int vx = pr_i16(r), vy = pr_i16(r), vz = pr_i16(r);
        if (r->err) return 1;
        remove_network_entity(g, eid);
        Entity *e = entity_create_by_legacy_id(w, type, 0);
        add_network_entity(g, e, eid, x, y, z, yaw, pitch);
        if (e) {
            /* handleSpawnMob: body and head yaw both come from the head pitch byte */
            e->rotationYawHead = e->prevRotationYawHead = head;
            e->renderYawOffset = e->prevRenderYawOffset = head;
            e->motionX = vx / 8000.0; e->motionY = vy / 8000.0; e->motionZ = vz / 8000.0;
        }
        read_metadata(r, e);
        return 1;
    }
    case SP_SPAWN_PAINTING: {
        int eid = pr_varint(r);
        uint8_t uuid[16]; pr_uuid(r, uuid);
        char title[32]; pr_string(r, title, sizeof title, 13);
        int x, y, z; pr_position(r, &x, &y, &z);
        int facing = pr_u8(r);
        if (r->err) return 1;
        remove_network_entity(g, eid);
        Entity *e = entity_create_by_name(w, "minecraft:painting");
        if (!e) return 1;
        add_network_entity(g, e, eid, x + 0.5, y + 0.5, z + 0.5, (float)(facing * 90), 0);
        entity_net_init_hanging(e, x, y, z, facing, title);   /* EntityPainting(world, pos, facing, title) */
        return 1;
    }
    case SP_SPAWN_PLAYER: {
        int eid = pr_varint(r);
        uint8_t uuid[16]; pr_uuid(r, uuid);
        double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
        float yaw = pr_i8(r) * 360 / 256.0f, pitch = pr_i8(r) * 360 / 256.0f;
        if (r->err) return 1;
        remove_network_entity(g, eid);
        Entity *e = entity_create_by_name(w, "minecraft:player");   /* EntityOtherPlayerMP: kind ENT_PLAYER, player NULL */
        const NetPlayerInfo *info = player_info(uuid, 0);            /* getPlayerInfo(uuid).getGameProfile() */
        if (e) profile_name_set(eid, info ? info->name : "");
        if (e) {
            e->eyeHeight = 1.62f;
            e->uuid_most = e->uuid_least = 0;
            for (int i = 0; i < 8; i++) {
                e->uuid_most = (int64_t)(((uint64_t)e->uuid_most << 8) | uuid[i]);
                e->uuid_least = (int64_t)(((uint64_t)e->uuid_least << 8) | uuid[8 + i]);
            }
        }
        add_network_entity(g, e, eid, x, y, z, yaw, pitch);
        if (e) e->rotationYawHead = e->prevRotationYawHead = e->renderYawOffset = e->prevRenderYawOffset = yaw;
        read_metadata(r, e);
        return 1;
    }
    case SP_ANIMATION: {
        size_t start = r->pos;
        int eid = pr_varint(r);
        if (g->player && eid == g->player->e.id) { r->pos = start; return 0; }   /* local player (wake up): handle_play */
        Entity *e = net_entity(g, eid);
        int anim = pr_u8(r);
        if (!e || r->err) return 1;
        if (anim == 0 || anim == 3) { e->swingProgressInt = -1; e->isSwingInProgress = 1; e->swinging_hand = anim == 3; }
        else if (anim == 1) { e->hurtTime = e->maxHurtTime = 10; }
        else if (anim == 2 && e->kind == ENT_PLAYER) {
            /* EntityPlayer.wakeUpPlayer(false, false, false) on the other player: up out of the bed, full size */
            ProfileName *pn = profile_of(eid);
            if (pn) pn->sleeping = 0;
            entity_set_size(e, 0.6f, 1.8f);
        }
        else if (anim == 4 || anim == 5) add_emitter(g, eid, anim == 4 ? PT_CRIT : PT_CRIT_MAGIC);   /* critical / sharpness hit */
        return 1;
    }
    case SP_ENTITY: {
        /* handleEntityMovement with SPacketEntity's zero move and no look: the interpolation is aimed at the server
         * position again and onGround is cleared (the packet carries no flag) */
        Entity *e = net_entity(g, pr_varint(r));
        if (!e || r->err || (g->player && e == &g->player->e)) return 1;
        entity_net_move_relative(e, 0, 0, 0, 0, 0.0f, 0.0f, 0);
        return 1;
    }
    case SP_ENTITY_REL_MOVE: case SP_ENTITY_LOOK_MOVE: case SP_ENTITY_LOOK: {
        Entity *e = net_entity(g, pr_varint(r));
        int dx = 0, dy = 0, dz = 0;
        if (id != SP_ENTITY_LOOK) { dx = pr_i16(r); dy = pr_i16(r); dz = pr_i16(r); }
        float yaw = 0, pitch = 0;
        if (id != SP_ENTITY_REL_MOVE) { yaw = pr_i8(r) * 360 / 256.0f; pitch = pr_i8(r) * 360 / 256.0f; }
        int on_ground = pr_bool(r);
        if (!e || r->err || (g->player && e == &g->player->e)) return 1;
        entity_net_move_relative(e, dx, dy, dz, id != SP_ENTITY_REL_MOVE, yaw, pitch, on_ground);   /* serverPos += d, interpolate */
        return 1;
    }
    case SP_ENTITY_TELEPORT: {
        Entity *e = net_entity(g, pr_varint(r));
        double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
        float yaw = pr_i8(r) * 360 / 256.0f, pitch = pr_i8(r) * 360 / 256.0f;
        int on_ground = pr_bool(r);
        if (!e || r->err || (g->player && e == &g->player->e)) return 1;
        entity_net_teleport(e, x, y, z, yaw, pitch, on_ground);
        return 1;
    }
    case SP_ENTITY_HEAD_LOOK: {
        Entity *e = net_entity(g, pr_varint(r));
        float yaw = pr_i8(r) * 360 / 256.0f;
        if (e && !r->err) e->rotationYawHead = yaw;
        return 1;
    }
    case SP_ENTITY_VELOCITY: {
        Entity *e = net_entity(g, pr_varint(r));
        int vx = pr_i16(r), vy = pr_i16(r), vz = pr_i16(r);
        if (e && !r->err) { e->motionX = vx / 8000.0; e->motionY = vy / 8000.0; e->motionZ = vz / 8000.0; }
        return 1;
    }
    case SP_DESTROY_ENTITIES: {
        int n = pr_varint(r);
        for (int i = 0; i < n && !r->err; i++) remove_network_entity(g, pr_varint(r));
        return 1;
    }
    case SP_ENTITY_METADATA: {
        Entity *e = net_entity(g, pr_varint(r));
        read_metadata(r, e);
        return 1;
    }
    case SP_ENTITY_EQUIPMENT: {
        Entity *e = net_entity(g, pr_varint(r));
        int slot = pr_varint(r);
        ItemStack st = pr_slot(r);
        if (e && !r->err) entity_set_equipment(e, slot, st);
        else stack_free(&st);
        return 1;
    }
    case SP_ENTITY_STATUS: {
        size_t start = r->pos;
        Entity *e = net_entity(g, pr_i32(r));
        int op = pr_i8(r);
        if (r->err || !e || e->player) { r->pos = start; return 0; }   /* the local player's statuses: handle_play */
        if (entity_net_living_status(e, op)) {
            /* hurt / death / shield / teleport (the death animation removes the corpse after 20 ticks) */
        } else if (op == 4 && entity_is_type(e, "evocation_fangs")) {
            /* EntityEvokerFangs.handleStatusUpdate(4): the bite starts (attack sound unless silent, client countdown) */
            entity_set_int(e, "fangs.client_side_attack_started", 1);
        } else {
            world_set_entity_state(e, op);
        }
        /* an entity a Forge mod's class simulates: its own handleStatusUpdate (a boss's client-side effects) */
        if (g_mods_entity_status_hook) g_mods_entity_status_hook(e, op);
        return 1;
    }
    case SP_COLLECT_ITEM: {
        /* handleCollectItem: the pickup sound (from NetHandlerPlayClient.avRandomizer, its own Random), the item's
         * stack count set to the amount picked up, a ParticleItemPickup flying it to the collector (the local player
         * when the collector is unknown), then the entity leaves the world */
        JRandom *av_randomizer = av_rand();   /* the same field handleParticles draws from */
        int item = pr_varint(r);
        int collector_id = pr_varint(r);
        int amount = pr_varint(r);
        Entity *e = world_entity_by_id(w, item);
        if (e && !r->err) {
            Entity *collector = world_entity_by_id(w, collector_id);
            if (!collector && g->player) collector = &g->player->e;
            int orb = e->kind == ENT_XP_ORB;
            float pitch = jr_float_diff(av_randomizer) * (orb ? 0.35f : 1.4f) + (orb ? 0.9f : 2.0f);
            world_play_sound(w, NULL, e->posX, e->posY, e->posZ, orb ? "entity.experience_orb.pickup" : "entity.item.pickup",
                             SC_PLAYERS, orb ? 0.1f : 0.2f, pitch);
            if (e->kind == ENT_ITEM) e->item.count = amount;
            if (collector)
                world_spawn_particle(w, PT_ITEM_TAKE, e->posX, e->posY, e->posZ, (double)collector->id, 0, 0,
                                     e->kind == ENT_ITEM ? amount : 0);
            remove_network_entity(g, item);
        }
        return 1;
    }
    default:
        return 0;
    }
}
#endif

/* ================================================================== play packets */
static void handle_join_game(Game *g, PRead *r) {
    int eid = pr_i32(r);
    int gm = pr_u8(r);
    int hardcore = (gm & 8) != 0;
    gm &= ~8;
    int dim = pr_i32(r);
    int difficulty = pr_u8(r);
    int max_players = pr_u8(r);
    char level_type[17];
    pr_string(r, level_type, sizeof level_type, 16);
    int reduced = pr_bool(r);
    if (r->err) { net_disconnect(g, "Malformed Join Game packet"); return; }
    /* FML's ClientConnectedToServerEvent: the session is up, MODDED or VANILLA as FML's handshake went [fgmisc] */
    mods_event_client_connection(1, g_net.local | fml_client_join_game() << 1);
    /* createPlayer(..., client.player == null ? new RecipeBookClient() : the old book) */
    if (!g->player) adv_recipe_book_clear();
    g_net.valid_health = 0;          /* a new EntityPlayerSP */
    if (g->world) destroy_world(g, g->world, 1);
    else sound_stop_all();           /* Minecraft.loadWorld(new WorldClient): SoundHandler.stopSounds */
    reset_session_state();
    g_net.entity_id = eid;
    g_net.dimension = dim;
    g_net.max_players = max_players;
    g_net.hardcore = hardcore;
    g_net.difficulty = difficulty;
    g_net.reduced_debug = reduced;
    snprintf(g_net.level_type, sizeof g_net.level_type, "%s", level_type);
    World *w = create_remote_world(g, dim, gm, difficulty, hardcore, level_type);
    g->world = w;
    Player *p = player_create(w);
    world_remove_entity_ptr(w, &p->e);       /* re-register under the server's entity id */
    world_add_entity_id(w, &p->e, eid);
    if (g_net.have_uuid) {                   /* EntityPlayer's constructor: its UUID is its profile's */
        p->e.uuid_most = p->e.uuid_least = 0;
        for (int i = 0; i < 8; i++) {
            p->e.uuid_most = (int64_t)((uint64_t)p->e.uuid_most << 8 | g_net.uuid[i]);
            p->e.uuid_least = (int64_t)((uint64_t)p->e.uuid_least << 8 | g_net.uuid[8 + i]);
        }
    }
    p->e.dimension = dim;
    player_set_game_type(p, gm > 3 ? 0 : gm);
    g_net.server_flying = p->is_flying;   /* the server derives the same capabilities from the game mode */
    entity_set_position(&p->e, 8.5, 64.0, 8.5);
    g->player = p;
    log_info("net: joined game: entity %d, dimension %d, game mode %d, difficulty %d, level type %s", eid, dim, gm, difficulty, level_type);
    g_net_join_serial++;
    g_net_quiet_world_change = 0;
    if (g_net_hooks.world_created) g_net_hooks.world_created(g, w);
    send_brand_and_settings();
}

static void handle_respawn(Game *g, PRead *r) {
    int dim = pr_i32(r);
    int difficulty = pr_u8(r);
    int gm = pr_u8(r);
    char level_type[17];
    pr_string(r, level_type, sizeof level_type, 16);
    if (r->err || !g->world || !g->player) return;
    Player *p = g->player;
    if (dim != g_net.dimension) {
        g_net.done_loading_terrain = 0;
        World *ow = g->world;
        World *nw = create_remote_world(g, dim, gm, difficulty, ow->info.hardcore, level_type);
        nw->on_block_change = ow->on_block_change;
        nw->on_light_change = ow->on_light_change;
        nw->listener_ctx = ow->listener_ctx;
        world_remove_entity_ptr(ow, &p->e);
        g->world = NULL;
        destroy_world(g, ow, 0);
        g->world = nw;
        world_add_entity_id(nw, &p->e, g_net.entity_id);
        p->e.dimension = dim;
        g_net.dimension = dim;
        clear_window();
        if (g_net_hooks.world_created) g_net_hooks.world_created(g, nw);
    }
    g_net_quiet_world_change = 0;   /* SC|ptravel announced this respawn and no other */
    /* Minecraft.setDimensionAndSpawnPlayer: a fresh EntityPlayerSP, with no hook out and no hand in use, and it is
     * the render view entity again */
    g_net.valid_health = 0;
    g_net.camera_entity_id = 0;
    p->fishing_hook = NULL;
    p->using_hand = 0;
    p->item_in_use_count = 0;
    g->world->info.difficulty = difficulty;
    p->dead = 0;
    p->e.isDead = 0;
    p->e.health = 20.0f;
    p->e.deathTime = 0;
    p->e.hurtTime = 0;
    p->e.fire = 0;
    p->e.fallDistance = 0;
    p->e.motionX = p->e.motionY = p->e.motionZ = 0;
    p->is_hitting = 0;
    player_set_game_type(p, gm > 3 ? 0 : gm);
    g_net.server_flying = p->is_flying;
    g_net.have_last = 0;
}

static void handle_player_pos_look(Game *g, PRead *r) {
    double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
    float yaw = pr_f32(r), pitch = pr_f32(r);
    int flags = pr_u8(r);
    int teleport_id = pr_varint(r);
    Player *p = g->player;
    if (r->err || !p) return;
    Entity *e = &p->e;
    if (flags & 0x01) x += e->posX; else e->motionX = 0;
    if (flags & 0x02) y += e->posY; else e->motionY = 0;
    if (flags & 0x04) z += e->posZ; else e->motionZ = 0;
    if (flags & 0x08) yaw += e->rotationYaw;       /* Y_ROT */
    if (flags & 0x10) pitch += e->rotationPitch;   /* X_ROT */
    /* Entity.setPositionAndRotation */
    e->prevPosX = x; e->prevPosY = y; e->prevPosZ = z;
    entity_set_position(e, x, y, z);
    e->lastTickPosX = x; e->lastTickPosY = y; e->lastTickPosZ = z;
    pitch = pitch < -90.0f ? -90.0f : pitch > 90.0f ? 90.0f : pitch;
    e->rotationYaw = e->prevRotationYaw = fmodf(yaw, 360.0f);
    e->rotationPitch = e->prevRotationPitch = fmodf(pitch, 360.0f);
    Buf b = {0};
    pw_varint(&b, teleport_id);
    send_packet(CP_CONFIRM_TELEPORT, &b);
    g_net.teleports_confirmed++;
    b = (Buf){0};
    pw_f64(&b, e->posX);
    pw_f64(&b, e->bb.minY);
    pw_f64(&b, e->posZ);
    pw_f32(&b, e->rotationYaw);
    pw_f32(&b, e->rotationPitch);
    pw_bool(&b, 0);
    send_packet(CP_PLAYER_POSITION_ROTATION, &b);
    if (!g_net.done_loading_terrain) {
        g_net.done_loading_terrain = 1;
        if (g_net_hooks.terrain_loaded) g_net_hooks.terrain_loaded(g);
    }
}

static void handle_chat(Game *g, PRead *r) {
    char *json = pr_string_alloc(r, 32767);
    int type = pr_i8(r);
    static NetTextEvent events[32];
    int event_count = 0, failed = 0;
    char *text = net_text_format_events_ex(json, events, 32, &event_count, &failed);
    if (type != 2 && g_net_hooks.narrate) g_net_hooks.narrate(g, type, json);   /* [gui] the narrator's listener */
    free(json);
    if (failed) {
        /* the TextComponentTranslation threw while the line was being added (handleChat runs as a scheduled task,
         * and Util.runTask logs the exception): nothing reaches the chat */
        log_warn("Error executing task: a translation in a chat component could not be formatted");
        free(text);
        return;
    }
    g_net.chat_received++;
    snprintf(g_net.last_chat, sizeof g_net.last_chat, "%s", text);
    if (g_net_hooks.chat_events) g_net_hooks.chat_events(g, type, text, events, event_count);
    if (g_net_hooks.chat) {
        g_net_hooks.chat(g, type, text);
    } else if (type == 2) {
        if (g_net_hooks.overlay_message) g_net_hooks.overlay_message(g, text);
        else { snprintf(g->title_overlay, sizeof g->title_overlay, "%s", text); g->title_overlay_time = 60; }
    } else {
        game_chat(g, "%s", text);
    }
    free(text);
}

/* GuiIngame.displayTitle, including its quirks: the fields of a TIMES-less packet read as 0, so CLEAR zeroes the
 * fade times (a later title stays invisible until the server sends TIMES again), and RESET keeps the subtitle. */
static void display_title(Game *g, const char *title, const char *subtitle, int fade_in, int stay, int fade_out) {
    if (!title && !subtitle && fade_in < 0 && stay < 0 && fade_out < 0) {
        g_net.title[0] = g_net.subtitle[0] = 0;
        g_net.title_ticks = 0;
    } else if (title) {
        snprintf(g_net.title, sizeof g_net.title, "%s", title);
        g_net.title_ticks = g_net.title_fade_in + g_net.title_stay + g_net.title_fade_out;
    } else if (subtitle) {
        snprintf(g_net.subtitle, sizeof g_net.subtitle, "%s", subtitle);
    } else {
        if (fade_in >= 0) g_net.title_fade_in = fade_in;
        if (stay >= 0) g_net.title_stay = stay;
        if (fade_out >= 0) g_net.title_fade_out = fade_out;
        if (g_net.title_ticks > 0) g_net.title_ticks = g_net.title_fade_in + g_net.title_stay + g_net.title_fade_out;
    }
    if (g_net_hooks.display_title) g_net_hooks.display_title(g, title, subtitle, fade_in, stay, fade_out);
}

static void handle_title(Game *g, PRead *r) {
    int action = pr_varint(r);
    char *json, *s;
    switch (action) {
    case 0: case 1: case 2:
        json = pr_string_alloc(r, 32767);
        s = net_text_format_json(json);
        if (!r->err) {
            if (action == 0) display_title(g, s, NULL, -1, -1, -1);
            else if (action == 1) display_title(g, NULL, s, -1, -1, -1);
            else if (g_net_hooks.overlay_message) g_net_hooks.overlay_message(g, s);   /* setOverlayMessage(s, false) */
            else { snprintf(g->title_overlay, sizeof g->title_overlay, "%s", s); g->title_overlay_time = 60; }
        }
        free(s); free(json);
        break;
    case 3: {
        int a = pr_i32(r), b = pr_i32(r), c = pr_i32(r);
        if (!r->err) display_title(g, NULL, NULL, a, b, c);
        break;
    }
    case 4:
        display_title(g, NULL, NULL, 0, 0, 0);          /* CLEAR */
        break;
    case 5:                                             /* RESET: displayTitle("", "", -1, -1, -1) + default times */
        display_title(g, "", "", -1, -1, -1);
        g_net.title_fade_in = 10; g_net.title_stay = 70; g_net.title_fade_out = 20;
        if (g_net_hooks.default_title_times) g_net_hooks.default_title_times(g);   /* [gui] setDefaultTitlesTimes */
        break;
    default: break;
    }
}

static void handle_change_game_state(Game *g, PRead *r) {
    int state = pr_u8(r);
    float value = pr_f32(r);
    World *w = g->world;
    Player *p = g->player;
    if (r->err || !p) return;
    int iv = (int)floor(value + 0.5f);
    switch (state) {
    case 0: game_chat(g, "%s", tr("tile.bed.notValid", "Your home bed was missing or obstructed")); break;
    case 1: w->info.raining = 1; w->rain_strength = w->prev_rain_strength = 0.0f; break;
    case 2: w->info.raining = 0; w->rain_strength = w->prev_rain_strength = 1.0f; break;
    case 3: player_set_game_type(p, iv < 0 || iv > 3 ? 0 : iv); w->info.game_type = p->game_type; break;
    case 4:
        /* 0: respawn right away behind GuiDownloadTerrain; 1: GuiWinGame, which respawns when closed; others: nothing */
        if (iv == 1) {
            if (g_net_hooks.show_credits) g_net_hooks.show_credits(g);
            else net_send_respawn();
        } else if (iv == 0) {
            net_send_respawn();
            if (g_net_hooks.download_terrain) g_net_hooks.download_terrain(g);
        }
        break;
    case 5: if (g_net_hooks.demo_event) g_net_hooks.demo_event(g, value); break;   /* [gui] the demo */
    case 6:
        world_play_sound(w, NULL, p->e.posX, p->e.posY + player_get_eye_height(p), p->e.posZ, "entity.arrow.hit_player", SC_PLAYERS, 0.18f, 0.45f);
        break;
    case 7: w->rain_strength = w->prev_rain_strength = value; break;
    case 8: w->thunder_strength = w->prev_thunder_strength = value; break;
    case 10:
        world_spawn_particle(w, PT_MOB_APPEARANCE, p->e.posX, p->e.posY, p->e.posZ, 0, 0, 0, 0);
        world_play_sound(w, NULL, p->e.posX, p->e.posY, p->e.posZ, "entity.elder_guardian.curse", SC_HOSTILE, 1.0f, 1.0f);
        break;
    default: break;
    }
}

/* SPacketMaps -> maps.c (MapItemRenderer sees the new colours on the next frame) */
static void handle_map(Game *g, PRead *r) {
    int id = pr_varint(r);
    int scale = pr_i8(r);
    int tracking = pr_bool(r);
    int deco_count = pr_varint(r);
    if (r->err || deco_count < 0 || deco_count > 256) return;
    uint8_t deco[256 * 3];
    for (int i = 0; i < deco_count && !r->err; i++) {
        deco[i * 3] = (uint8_t)pr_u8(r);               /* type << 4 | rotation */
        deco[i * 3 + 1] = (uint8_t)pr_i8(r);
        deco[i * 3 + 2] = (uint8_t)pr_i8(r);
    }
    int columns = pr_u8(r), rows = 0, min_x = 0, min_z = 0;
    uint8_t *data = NULL;
    size_t len = 0;
    if (columns > 0) {
        rows = pr_u8(r);
        min_x = pr_u8(r);
        min_z = pr_u8(r);
        data = pr_bytearray(r, &len, 16384);
        if (!data || len < (size_t)columns * (size_t)rows) { free(data); return; }
    }
    if (!r->err && g->world) {
        maps_apply_packet(g->world, id, scale, tracking, deco, deco_count, min_x, min_z, columns, rows, data);
        g_net.maps_received++;
    }
    free(data);
}

/* SPacketAdvancementInfo -> ClientAdvancementManager.read: on firstSync the list and the progress start over; the
 * removed advancements go (with their children), the new ones are loaded (AdvancementList.loadAdvancements: passes
 * until every parent resolves), and each progress update replaces that advancement's progress - with a toast when
 * it leaves the advancement done and its display asks for one (not on the first sync). */
typedef struct {
    char *id, *parent, *title, *description, *background;
    int has_display, frame, flags;
    ItemStack icon;
    float x, y;
    char **criteria; int criteria_count;
    char ***reqs; int *req_len; int req_count;
} NetAdvDef;

static void adv_def_free(NetAdvDef *d) {
    free(d->id); free(d->parent); free(d->title); free(d->description); free(d->background);
    stack_free(&d->icon);
    for (int k = 0; k < d->criteria_count; k++) free(d->criteria[k]);
    free(d->criteria);
    for (int g = 0; g < d->req_count; g++) {
        for (int k = 0; k < d->req_len[g]; k++) free(d->reqs[g][k]);
        free(d->reqs[g]);
    }
    free(d->reqs);
    free(d->req_len);
}

/* the iteration order of a java.util.HashMap<ResourceLocation, ?> the ids were put into in this order: perm[k] is
 * the index of its k-th entry. ResourceLocation.hashCode is 31 * namespace.hashCode() + path.hashCode(), with
 * "minecraft" when the id names none. */
static void net_rl_hashmap_order(const char **ids, int n, int *perm) {
    if (n <= 0) return;
    int32_t *h = xmalloc(sizeof(int32_t) * (size_t)n);
    for (int i = 0; i < n; i++) {
        if (!ids[i]) ids[i] = "";
        const char *colon = strchr(ids[i], ':');
        char ns[128];
        snprintf(ns, sizeof ns, "%.*s", colon ? (int)(colon - ids[i]) : 0, ids[i]);
        h[i] = (int32_t)(31u * (uint32_t)java_string_hash(ns[0] ? ns : "minecraft") + (uint32_t)java_string_hash(colon ? colon + 1 : ids[i]));
    }
    java_hashmap_order_keys(h, ids, n, perm);
    free(h);
}

static void handle_advancement_info(Game *g, PRead *r) {
    int first_sync = pr_bool(r);
    int n = pr_varint(r);
    if (r->err || n < 0 || n > 65536) return;
    NetAdvDef *defs = xcalloc((size_t)n + 1, sizeof *defs);
    int nd = 0;
    for (int i = 0; i < n && !r->err; i++) {
        NetAdvDef *d = &defs[nd++];
        d->id = pr_string_alloc(r, 32767);
        if (pr_bool(r)) d->parent = pr_string_alloc(r, 32767);
        if ((d->has_display = pr_bool(r)) != 0) {                /* DisplayInfo.read */
            d->title = pr_string_alloc(r, 32767);
            d->description = pr_string_alloc(r, 32767);
            d->icon = pr_slot(r);
            d->frame = pr_varint(r);
            d->flags = pr_i32(r);
            if (d->flags & 1) d->background = pr_string_alloc(r, 32767);
            d->x = pr_f32(r);
            d->y = pr_f32(r);
        }
        int criteria = pr_varint(r);                             /* Criterion.criteriaFromNetwork */
        if (criteria < 0 || criteria > 65536) { r->err = 1; break; }
        d->criteria = xcalloc((size_t)criteria + 1, sizeof(char *));
        for (int k = 0; k < criteria && !r->err; k++) d->criteria[d->criteria_count++] = pr_string_alloc(r, 32767);
        int reqs = pr_varint(r);
        if (reqs < 0 || reqs > 65536) { r->err = 1; break; }
        d->reqs = xcalloc((size_t)reqs + 1, sizeof(char **));
        d->req_len = xcalloc((size_t)reqs + 1, sizeof(int));
        for (int k = 0; k < reqs && !r->err; k++) {
            int m = pr_varint(r);
            if (m < 0 || m > 65536) { r->err = 1; break; }
            d->reqs[k] = xcalloc((size_t)m + 1, sizeof(char *));
            d->req_count++;
            for (int jx = 0; jx < m && !r->err; jx++) d->reqs[k][d->req_len[k]++] = pr_string_alloc(r, 32767);
        }
    }
    int removed = r->err ? 0 : pr_varint(r);
    char **gone = xcalloc((size_t)(removed > 0 && removed <= 65536 ? removed : 0) + 1, sizeof(char *));
    int ngone = 0;
    for (int i = 0; i < removed && removed <= 65536 && !r->err; i++) gone[ngone++] = pr_string_alloc(r, 32767);
    int progress = r->err ? 0 : pr_varint(r);
    /* the progress map: id, then criterion -> (obtained, date) */
    typedef struct { char *id; char **names; int64_t *times; int count; } NetAdvProgress;
    NetAdvProgress *prog = xcalloc((size_t)(progress > 0 && progress <= 65536 ? progress : 0) + 1, sizeof *prog);
    int nprog = 0;
    for (int i = 0; i < progress && progress <= 65536 && !r->err; i++) {
        NetAdvProgress *q = &prog[nprog++];
        q->id = pr_string_alloc(r, 32767);
        int criteria = pr_varint(r);
        if (criteria < 0 || criteria > 65536) { r->err = 1; break; }
        q->names = xcalloc((size_t)criteria + 1, sizeof(char *));
        q->times = xcalloc((size_t)criteria + 1, sizeof(int64_t));
        for (int k = 0; k < criteria && !r->err; k++) {
            char *name = pr_string_alloc(r, 32767);
            if (pr_bool(r)) { q->names[q->count] = name; q->times[q->count++] = pr_i64(r) / 1000; }
            else free(name);
        }
    }
    if (!r->err) {
        /* ClientAdvancementManager.read with firstSync: the list and the progress start over (the recipe book is
         * another object, RecipeBookClient, and stays) */
        adv_client_begin(first_sync);
        for (int i = 0; i < ngone; i++) adv_client_remove(gone[i]);
        /* AdvancementList.loadAdvancements over the packet's HashMap (read in wire order into a new HashMap): passes
         * in its iteration order, as many as it takes for the parents to resolve */
        int *dorder = xmalloc(sizeof(int) * ((size_t)nd + 1));
        {
            const char **ids = xmalloc(sizeof(char *) * ((size_t)nd + 1));
            for (int i = 0; i < nd; i++) ids[i] = defs[i].id;
            net_rl_hashmap_order(ids, nd, dorder);
            free(ids);
        }
        int left = nd, pass = 1;
        uint8_t *done = xcalloc((size_t)nd + 1, 1);
        while (left > 0 && pass) {
            pass = 0;
            for (int oi = 0; oi < nd; oi++) {
                int i = dorder[oi];
                if (done[i]) continue;
                NetAdvDef *d = &defs[i];
                AdvClientDef cd;
                memset(&cd, 0, sizeof cd);
                cd.id = d->id; cd.parent = d->parent; cd.has_display = d->has_display;
                cd.title_json = d->title; cd.description_json = d->description;
                cd.icon = stack_copy(&d->icon);
                cd.frame = d->frame; cd.flags = d->flags; cd.background = d->background;
                cd.x = d->x; cd.y = d->y;
                cd.criteria = (const char *const *)d->criteria; cd.criteria_count = d->criteria_count;
                cd.requirements = (const char *const *const *)d->reqs; cd.requirement_len = d->req_len;
                cd.requirement_count = d->req_count;
                if (!adv_client_define(&cd)) { stack_free(&cd.icon); continue; }
                done[i] = 1;
                left--;
                pass = 1;
            }
        }
        for (int i = 0; i < nd; i++)
            if (!done[i]) log_warn("Couldn't load advancement %s (its parent %s is not known)", defs[i].id, defs[i].parent ? defs[i].parent : "-");
        free(done);
        free(dorder);
        /* the progressUpdates HashMap, in its iteration order (which is also the order the toasts queue in) */
        int *porder = xmalloc(sizeof(int) * ((size_t)nprog + 1));
        {
            const char **ids = xmalloc(sizeof(char *) * ((size_t)nprog + 1));
            for (int i = 0; i < nprog; i++) ids[i] = prog[i].id;
            net_rl_hashmap_order(ids, nprog, porder);
            free(ids);
        }
        for (int oi = 0; oi < nprog; oi++) {
            int i = porder[oi];
            Advancement *a = adv_client_get(prog[i].id);
            if (!a) { log_warn("Server informed client about progress for unknown advancement %s", prog[i].id); continue; }
            adv_client_set_progress(a, (const char *const *)prog[i].names, prog[i].times, prog[i].count);
            g_net.advancements_received++;
            if (!first_sync && adv_is_done(a) && a->has_display && a->show_toast && g_net_hooks.advancement_toast)
                g_net_hooks.advancement_toast(g, a);
        }
        free(porder);
    }
    for (int i = 0; i < nd; i++) adv_def_free(&defs[i]);
    free(defs);
    for (int i = 0; i < ngone; i++) free(gone[i]);
    free(gone);
    for (int i = 0; i < nprog; i++) {
        free(prog[i].id);
        for (int k = 0; k < prog[i].count; k++) free(prog[i].names[k]);
        free(prog[i].names);
        free(prog[i].times);
    }
    free(prog);
}

/* ------------------------------------------------------------------ the PLAY packets handle_play dispatches */
static void handle_keep_alive(PRead *r) {
    int64_t k = pr_i64(r);
    Buf b = {0};
    pw_i64(&b, k);
    send_packet(CP_KEEP_ALIVE, &b);
    g_net.keep_alives_answered++;
}

static void handle_disconnect(Game *g, PRead *r) {
    char *json = pr_string_alloc(r, 32767);
    disconnect_json(g, json);
    free(json);
}

static void handle_unload_chunk(Game *g, PRead *r) {
    World *w = g->world;
    int cx = pr_i32(r), cz = pr_i32(r);
    if (r->err) return;
    Chunk *c = world_get_chunk_if_loaded(w, cx, cz);
    if (c) {
        c->is_modified = 0;
        world_mark_render_dirty(w, cx * 16, 0, cz * 16, cx * 16 + 15, 255, cz * 16 + 15);
        world_unload_chunk(w, cx, cz);
    }
}

static void handle_block_change(Game *g, PRead *r) {
    World *w = g->world;
    int x, y, z;
    pr_position(r, &x, &y, &z);
    int32_t st = pr_varint(r);
    if (!r->err) set_block_remote(w, x, y, z, st);
}

static void handle_multi_block_change(Game *g, PRead *r) {
    World *w = g->world;
    int cx = pr_i32(r), cz = pr_i32(r);
    int n = pr_varint(r);
    for (int i = 0; i < n && !r->err; i++) {
        int h = pr_u8(r), yy = pr_u8(r);
        int32_t st = pr_varint(r);
        if (r->err) break;
        set_block_remote(w, cx * 16 + ((h >> 4) & 15), yy, cz * 16 + (h & 15), st);
    }
}

static void handle_spawn_position(Game *g, PRead *r) {
    World *w = g->world;
    Player *p = g->player;
    int x, y, z;
    pr_position(r, &x, &y, &z);
    if (r->err) return;
    p->spawn_x = x; p->spawn_y = y; p->spawn_z = z;
    p->has_spawn = 1;
    p->spawn_forced = 1;
    w->info.spawn_x = x; w->info.spawn_y = y; w->info.spawn_z = z;
}

static void handle_time_update(Game *g, PRead *r) {
    World *w = g->world;
    int64_t total = pr_i64(r), time = pr_i64(r);
    if (r->err) return;
    w->info.total_time = total;
    /* WorldClient.setWorldTime: negative time = doDaylightCycle false */
    if (time < 0) { w->info.world_time = -time; g_net.daylight_cycle = 0; }
    else { w->info.world_time = time; g_net.daylight_cycle = 1; }
}

static void handle_player_abilities(Game *g, PRead *r) {
    Player *p = g->player;
    int flags = pr_i8(r);
    float fly = pr_f32(r), walk = pr_f32(r);
    if (r->err) return;
    p->disable_damage = (flags & 1) != 0;
    p->is_flying = (flags & 2) != 0;
    g_net.server_flying = p->is_flying;
    p->allow_flying = (flags & 4) != 0;
    p->is_creative = (flags & 8) != 0;
    p->fly_speed = fly;
    p->walk_speed = walk;
}

static void handle_held_item_change(Game *g, PRead *r) {
    Player *p = g->player;
    int slot = pr_i8(r);
    if (!r->err && slot >= 0 && slot < 9) p->current_item = slot;
}

static void handle_set_slot(Game *g, PRead *r) {
    Player *p = g->player;
    int window = pr_i8(r);
    int slot = pr_i16(r);
    ItemStack st = pr_slot(r);
    if (r->err) { stack_free(&st); return; }
    tutorial_handle_set_slot(&st);   /* [gui] NetHandlerPlayClient.handleSetSlot: Tutorial.handleSetSlot first */
    if (window == -1) set_stack(&p->cursor, st);
    else if (window == -2) {
        ItemStack *dst = slot >= 0 && slot < INV_MAIN ? &p->main[slot] : slot >= 36 && slot < 40 ? &p->armor[slot - 36] : slot == 40 ? &p->offhand : NULL;
        if (dst) set_stack(dst, st); else stack_free(&st);
    } else {
        if (window == 0 && slot >= 36 && slot < 45 && !stack_empty(&st)) {
            /* handleSetSlot: a hotbar stack that appeared or grew bobs for 5 frames (pick-up animation) */
            const ItemStack *old = &p->main[slot - 36];
            if (stack_empty(old) || old->count < st.count) st.animations_to_go = 5;
        }
        window_set(p, window, slot, st);
    }
    if (g_net_hooks.window_items_changed) g_net_hooks.window_items_changed(g, window);
}

static void handle_window_items(Game *g, PRead *r) {
    Player *p = g->player;
    int window = pr_u8(r);
    int n = pr_i16(r);
    for (int i = 0; i < n && !r->err; i++) {
        ItemStack st = pr_slot(r);
        if (r->err) { stack_free(&st); break; }
        window_set(p, window, i, st);
    }
    if (window != 0 && window == g_net.window_id && n <= NET_MAX_WINDOW_SLOTS) g_net.window_item_count = n;
    if (g_net_hooks.window_items_changed) g_net_hooks.window_items_changed(g, window);
}

static void handle_open_window(Game *g, PRead *r) {
    int window = pr_u8(r);
    char type[64];
    pr_string(r, type, sizeof type, 32);
    char *json = pr_string_alloc(r, 32767);
    int slots = pr_u8(r);
    int entity = !strcmp(type, "EntityHorse") ? pr_i32(r) : 0;
    char *title = net_text_format_json(json);
    free(json);
    if (!r->err) net_client_open_window(g, window, type, title, slots, entity);
    free(title);
}

static void handle_close_window(Game *g, PRead *r) {
    Player *p = g->player;
    pr_u8(r);
    clear_window();
    if (p) stack_free(&p->cursor);   /* EntityPlayerSP.closeScreenAndDropStack: the cursor stack is discarded */
    if (g_net_hooks.close_window) g_net_hooks.close_window(g);
}

static void handle_window_property(Game *g, PRead *r) {
    int window = pr_u8(r), prop = pr_i16(r), value = pr_i16(r);
    if (r->err) return;
    if (window == g_net.window_id && prop >= 0 && prop < 16) g_net.window_props[prop] = value;
    if (g_net_hooks.window_property) g_net_hooks.window_property(g, window, prop, value);
}

static void handle_confirm_transaction(PRead *r) {
    int window = pr_u8(r), action = pr_i16(r), accepted = pr_bool(r);
    if (!r->err && !accepted && (window == 0 || window == g_net.window_id)) net_send_confirm_transaction(window, action, 1);
}

static void handle_update_health(Game *g, PRead *r) {
    Player *p = g->player;
    float health = pr_f32(r);
    int food = pr_varint(r);
    float sat = pr_f32(r);
    if (r->err) return;
    /* EntityPlayerSP.setPlayerSPHealth (EntityLivingBase.setHealth clamps to [0, max health]) */
    float max = (float)entity_attribute(&p->e, ATTR_MAX_HEALTH);
    if (!g_net.valid_health) {
        p->e.health = health < 0.0f ? 0.0f : health > max ? max : health;
        g_net.valid_health = 1;
    } else {
        float f = p->e.health - health;
        if (f <= 0.0f) {
            p->e.health = health < 0.0f ? 0.0f : health > max ? max : health;
            if (f < 0.0f) p->e.hurtResistantTime = 20 / 2;              /* maxHurtResistantTime / 2 */
        } else {
            entity_net_set_last_damage(&p->e, f);
            p->e.hurtResistantTime = 20;
            if (!p->e.invulnerable) {                                   /* damageEntity(GENERIC, f) */
                float nh = p->e.health - f;
                p->e.health = nh < 0.0f ? 0.0f : nh > max ? max : nh;
            }
            p->e.maxHurtTime = 10;
            p->e.hurtTime = p->e.maxHurtTime;
            p->last_damage_ticks = 0;
        }
    }
    p->food.food_level = food;
    p->food.saturation = sat;
    if (health <= 0.0f) p->dead = 1;
}

static void handle_set_experience(Game *g, PRead *r) {
    Player *p = g->player;
    float bar = pr_f32(r);
    int level = pr_varint(r), total = pr_varint(r);
    if (r->err) return;
    p->xp = bar; p->xp_level = level; p->xp_total = total;
}

static void handle_effect(Game *g, PRead *r) {
    World *w = g->world;
    Player *p = g->player;
    int type = pr_i32(r);
    int x, y, z;
    pr_position(r, &x, &y, &z);
    int data = pr_i32(r);
    int server_wide = pr_bool(r);
    if (r->err) return;
    if (type == 2001) data = fml_state_id_in(data);     /* [fgmisc] a block's state id, in the server's numbers */
    else if (type == 1010) data = fml_item_in(data);    /* a record's item id */
    if (!server_wide) { world_play_event(w, NULL, type, x, y, z, data); return; }
    /* World.playBroadcastSound -> RenderGlobal.broadcastSound: heard at full volume from 2 blocks towards the source */
    if (!p || (type != 1023 && type != 1028 && type != 1038)) return;
    double dx = x - p->e.posX, dy = y - p->e.posY, dz = z - p->e.posZ, d = sqrt(dx * dx + dy * dy + dz * dz);
    double sx = p->e.posX, sy = p->e.posY, sz = p->e.posZ;
    if (d > 0.0) { sx += dx / d * 2.0; sy += dy / d * 2.0; sz += dz / d * 2.0; }
    world_play_sound(w, NULL, sx, sy, sz, type == 1023 ? "entity.wither.spawn" : type == 1038 ? "block.end_portal.spawn" : "entity.enderdragon.death",
                     SC_HOSTILE, type == 1028 ? 5.0f : 1.0f, 1.0f);
}

static void handle_sound_effect(Game *g, PRead *r) {
    World *w = g->world;
    int sid = pr_varint(r), cat = pr_varint(r);
    int x = pr_i32(r), y = pr_i32(r), z = pr_i32(r);
    float vol = pr_f32(r), pitch = pr_f32(r);
    const char *name = net_sound_name(sid);
    if (!r->err && name) world_play_sound(w, NULL, x / 8.0, y / 8.0, z / 8.0, name, cat, vol, pitch);
}

static void handle_custom_sound(Game *g, PRead *r) {
    World *w = g->world;
    char name[257];
    pr_string(r, name, sizeof name, 256);
    int cat = pr_varint(r);
    int x = pr_i32(r), y = pr_i32(r), z = pr_i32(r);
    float vol = pr_f32(r), pitch = pr_f32(r);
    const char *n = strncmp(name, "minecraft:", 10) ? name : name + 10;
    if (!r->err) world_play_sound(w, NULL, x / 8.0, y / 8.0, z / 8.0, n, cat, vol, pitch);
}

static void handle_block_action(Game *g, PRead *r) {
    World *w = g->world;
    int x, y, z;
    pr_position(r, &x, &y, &z);
    int a = pr_u8(r), b = pr_u8(r);
    int block = pr_varint(r) & 0xFFF;
    if (!r->err && world_get_chunk_if_loaded(w, x >> 4, z >> 4)) {
        world_add_block_event(w, x, y, z, block_by_id(block), a, b);
        /* TileEntityChest / TileEntityEnderChest / TileEntityShulkerBox.receiveClientEvent(1, numPlayersUsing):
         * the lid the renderer animates follows the server's count, whoever opened it */
        int lidded = block == 54 || block == 146 || block == 130 || (block >= 219 && block <= 234);
        if (a == 1 && lidded && BS_ID(world_get_state(w, x, y, z)) == block) render_tile_set_chest_open(x, y, z, b > 0);
    }
}

static void handle_block_break_anim(Game *g, PRead *r) {
    int breaker = pr_varint(r);
    int x, y, z;
    pr_position(r, &x, &y, &z);
    int progress = pr_u8(r);          /* readUnsignedByte: -1 arrives as 255, which removes the entry */
    if (!r->err && g_net_hooks.block_break_progress) g_net_hooks.block_break_progress(g, breaker, x, y, z, progress);
}

static void handle_update_tile_entity(Game *g, PRead *r) {
    World *w = g->world;
    int x, y, z;
    pr_position(r, &x, &y, &z);
    int action = pr_u8(r);
    Nbt *t = pr_nbt(r);
    if (!r->err && t && world_get_chunk_if_loaded(w, x >> 4, z >> 4)) {
        update_tile_entity(w, action, t, x, y, z);
        world_mark_render_dirty(w, x, y, z, x, y, z);
        /* handleUpdateTileEntity: a command block's data arriving refreshes the GuiCommandBlock open on it */
        if (action == 2 && g_net_hooks.command_block_updated) g_net_hooks.command_block_updated(g, x, y, z);
    }
    nbt_free(t);
}

static void handle_sign_editor_open(Game *g, PRead *r) {
    int x, y, z;
    pr_position(r, &x, &y, &z);
    if (!r->err && g_net_hooks.open_sign_editor) g_net_hooks.open_sign_editor(g, x, y, z);
}

static void handle_combat_event(Game *g, PRead *r) {
    Player *p = g->player;
    int ev = pr_varint(r);
    if (ev == 1) {                     /* END_COMBAT: the duration and the attacker's id (Twitch metadata) */
        pr_varint(r);
        pr_i32(r);
    } else if (ev == 2) {
        int player_id = pr_varint(r);
        pr_i32(r);
        char *json = pr_string_alloc(r, 32767);
        char *msg = net_text_format_json(json);
        if (!r->err && p && player_id == p->e.id) {
            p->dead = 1;
            if (g_net_hooks.game_over) g_net_hooks.game_over(g, msg);
        }
        free(msg); free(json);
    }
}

static void handle_server_difficulty(Game *g, PRead *r) {
    World *w = g->world;
    /* handleServerDifficulty: the difficulty and its lock into the WorldClient's WorldInfo */
    int d = pr_u8(r);
    int locked = pr_bool(r);
    if (r->err) return;
    g_net.difficulty = d;
    if (w) { w->info.difficulty = d; w->info.difficulty_locked = locked; }
}

static void handle_player_list_header_footer(PRead *r) {
    char *h = pr_string_alloc(r, 32767), *f = pr_string_alloc(r, 32767);
    char *hs = net_text_format_json(h), *fs = net_text_format_json(f);
    snprintf(g_net.tab_header, sizeof g_net.tab_header, "%s", hs);
    snprintf(g_net.tab_footer, sizeof g_net.tab_footer, "%s", fs);
    free(h); free(f); free(hs); free(fs);
}

static void handle_world_border(Game *g, PRead *r) {
    World *w = g->world;
    /* NetHandlerPlayClient.handleWorldBorder: SPacketWorldBorder.apply to this WorldClient's own border (the
     * Nether's divides the centre it is given by 8, whichever border it came from) */
    WorldBorder *wb = world_border(w);
    int action = pr_varint(r);
    if (action == 0) {                                   /* SET_SIZE */
        double size = pr_f64(r);
        if (!r->err) wb_set_transition(wb, size);
    } else if (action == 1) {                            /* LERP_SIZE */
        double from = pr_f64(r), to = pr_f64(r);
        int64_t ms = pr_varlong(r);
        if (!r->err) wb_set_transition_lerp(wb, from, to, ms);
    } else if (action == 2) {                            /* SET_CENTER */
        double cx = pr_f64(r), cz = pr_f64(r);
        if (!r->err) wb_set_center(wb, cx, cz);
    } else if (action == 3) {                            /* INITIALIZE */
        double cx = pr_f64(r), cz = pr_f64(r), diameter = pr_f64(r), target = pr_f64(r);
        int64_t ms = pr_varlong(r);
        int size = pr_varint(r), warn_distance = pr_varint(r), warn_time = pr_varint(r);
        if (r->err) return;
        wb_set_center(wb, cx, cz);
        if (ms > 0) wb_set_transition_lerp(wb, diameter, target, ms);
        else wb_set_transition(wb, target);
        wb->world_size = size;
        wb_set_warning_distance(wb, warn_distance);
        wb_set_warning_time(wb, warn_time);
    } else if (action == 4) {                            /* SET_WARNING_TIME */
        int v = pr_varint(r);
        if (!r->err) wb_set_warning_time(wb, v);
    } else if (action == 5) {                            /* SET_WARNING_BLOCKS */
        int v = pr_varint(r);
        if (!r->err) wb_set_warning_distance(wb, v);
    }
}

static void handle_resource_pack_send(Game *g, PRead *r) {
    char url[1024], hash[64];
    pr_string(r, url, sizeof url, 32767);
    pr_string(r, hash, sizeof hash, 40);
    if (!r->err) handle_resource_pack(g, url, hash);
}

static void handle_tab_complete(Game *g, PRead *r) {
    int n = pr_varint(r);
    g_net.completion_count = 0;
    for (int i = 0; i < n && !r->err; i++) {
        char s[128];
        pr_string(r, s, sizeof s, 32767);
        if (!r->err && g_net.completion_count < NET_MAX_COMPLETIONS)
            snprintf(g_net.completions[g_net.completion_count++], sizeof g_net.completions[0], "%s", s);
    }
    g_net.completion_serial++;
    if (g_net_hooks.tab_complete) g_net_hooks.tab_complete(g);
}

static void handle_statistics(Game *g, PRead *r) {
    int n = pr_varint(r);
    for (int i = 0; i < n && !r->err; i++) {
        char name[160];
        pr_string(r, name, sizeof name, 32767);
        int value = pr_varint(r);
        if (r->err) break;
        stat_set(name, value);
        g_net.statistics_received++;
    }
    if (g_net_hooks.stats_updated) g_net_hooks.stats_updated(g);   /* IProgressMeter.onStatsUpdated */
}

static void handle_select_advancement_tab(PRead *r) {
    g_net.selected_advancement_tab[0] = 0;
    if (pr_bool(r)) pr_string(r, g_net.selected_advancement_tab, sizeof g_net.selected_advancement_tab, 32767);
}

static void handle_camera(Game *g, PRead *r) {
    /* handleCamera: setRenderViewEntity(packet.getEntity(world)) - an id this client has no entity for is
     * ignored, and the camera stays where it was */
    int eid = pr_varint(r);
    if (!r->err && net_entity(g, eid)) g_net.camera_entity_id = eid;
}

static void handle_cooldown(Game *g, PRead *r) {
    Player *p = g->player;
    int item = pr_varint(r), ticks = pr_varint(r);
    if (r->err) return;
    int slot = -1;
    for (int i = 0; i < 16; i++) {
        if (g_net.cooldowns[i].item == item) { slot = i; break; }
        if (slot < 0 && g_net.cooldowns[i].ticks == 0) slot = i;
    }
    if (slot >= 0) { g_net.cooldowns[slot].item = item; g_net.cooldowns[slot].ticks = ticks; }
    /* handleCooldown: the player's CooldownTracker (item bar sweep, ender pearl / chorus fruit / shield lockout) */
    if (p) { if (ticks == 0) player_cooldown_remove(&p->e, item); else player_cooldown_set(&p->e, item, ticks); }
}

static void handle_set_passengers(Game *g, PRead *r) {
    World *w = g->world;
    Player *p = g->player;
    int vehicle_id = pr_varint(r);
    int n = pr_varint(r);
    Entity *vehicle = world_entity_by_id(w, vehicle_id);
    if (p && vehicle_id == p->e.id) vehicle = &p->e;
    if (n < 0 || n > 32767) return;
    int *ids = xmalloc(sizeof(int) * (size_t)(n + 1));   /* every passenger the packet lists */
    for (int i = 0; i < n && !r->err; i++) ids[i] = pr_varint(r);
    if (r->err || !vehicle) { free(ids); return; }
    /* SPacketSetPassengers: passengers not listed any more dismount, the listed ones start riding */
    for (int i = vehicle->passenger_count - 1; i >= 0; i--) {
        Entity *pe = vehicle->passengers[i];
        int keep = 0;
        for (int k = 0; k < n; k++) if (pe && pe->id == ids[k]) keep = 1;
        if (!keep && pe) entity_dismount(pe);
    }
    for (int k = 0; k < n; k++) {
        Entity *pe = world_entity_by_id(w, ids[k]);
        if (p && ids[k] == p->e.id) pe = &p->e;
        if (pe && pe->riding != vehicle) entity_start_riding(pe, vehicle, 1);
    }
    free(ids);
}

static void handle_entity_attach(Game *g, PRead *r) {
    World *w = g->world;
    Player *p = g->player;
    /* SPacketEntityAttach is only used for leads in 1.12 (vehicles go through SPacketSetPassengers) */
    int eid = pr_i32(r), holder = pr_i32(r);
    if (r->err) return;
    Entity *e = world_entity_by_id(w, eid);
    if (!e) return;
    Entity *h = holder >= 0 ? world_entity_by_id(w, holder) : NULL;
    if (p && holder == p->e.id) h = &p->e;
    entity_set_int(e, "leash.leashed", h != NULL);
    entity_set_int(e, "leash.holder_id", h ? holder : 0);
    entity_set_int(e, "leash.knot", h && h->kind == ENT_HANGING);
}

static void handle_entity_effect(Game *g, PRead *r) {
    int eid = pr_varint(r);
    int potion = pr_i8(r), amplifier = pr_i8(r);
    int duration = pr_varint(r);
    int flags = pr_i8(r);
    if (r->err) return;
    if (entity_net_add_effect(net_entity(g, eid), potion, amplifier, duration, flags)) g_net.effects_received++;
}

static void handle_remove_entity_effect(Game *g, PRead *r) {
    int eid = pr_varint(r);
    int potion = pr_u8(r);
    if (!r->err) entity_net_remove_effect(net_entity(g, eid), potion);
}

static void handle_entity_properties(Game *g, PRead *r) {
    Entity *e = net_entity(g, pr_varint(r));
    int32_t n = pr_i32(r);
    for (int32_t i = 0; i < n && !r->err; i++) {
        char name[257];
        pr_string(r, name, sizeof name, 64);
        double base = pr_f64(r);
        int mods = pr_varint(r);
        int attr = r->err ? -1 : entity_net_attribute_begin(e, name, base);
        for (int k = 0; k < mods && !r->err; k++) {
            uint8_t u[16];
            pr_uuid(r, u);
            double amount = pr_f64(r);
            int op = pr_i8(r);
            int64_t most = 0, least = 0;
            for (int j = 0; j < 8; j++) { most = (int64_t)(((uint64_t)most << 8) | u[j]); least = (int64_t)(((uint64_t)least << 8) | u[8 + j]); }
            if (!r->err && attr >= 0) entity_net_attribute_modifier(e, attr, most, least, amount, op);
        }
        if (attr >= 0) g_net.attributes_received++;
    }
}

static void handle_move_vehicle(Game *g, PRead *r) {
    Player *p = g->player;
    double x = pr_f64(r), y = pr_f64(r), z = pr_f64(r);
    float yaw = pr_f32(r), pitch = pr_f32(r);
    Entity *v = r->err || !p ? NULL : entity_net_steered_vehicle(&p->e);
    if (!v) return;
    entity_net_set_position_and_rotation(v, x, y, z, yaw, pitch);
    net_send_vehicle_move(v->posX, v->posY, v->posZ, v->rotationYaw, v->rotationPitch);
    g_net.vehicle_moves++;
}

static void handle_place_ghost_recipe(Game *g, PRead *r) {
    /* handlePlaceGhostRecipe: only for the open container (window id), shown by its GuiRecipeBook */
    int window = pr_i8(r);
    int recipe = pr_varint(r);
    if (!r->err && window == g_net.window_id && recipe >= 11 && g_net_hooks.place_ghost_recipe)
        g_net_hooks.place_ghost_recipe(g, recipe - 11);
    g_net.ghost_recipes++;
}

static void handle_recipe_book(PRead *r) {
    /* handleRecipeBook: settings, then REMOVE / INIT / ADD of CraftingManager.REGISTRY ids */
    int state = pr_varint(r);
    int gui_open = pr_bool(r), filtering = pr_bool(r);
    int n = pr_varint(r);
    if (r->err || n < 0 || n > 65536) return;
    int *ids = xmalloc(sizeof(int) * (size_t)(n + 1));
    for (int i = 0; i < n; i++) ids[i] = pr_varint(r);
    int m = 0, *shown = NULL;
    if (state == 0) {
        m = pr_varint(r);
        if (m < 0 || m > 65536) m = 0;
        shown = xmalloc(sizeof(int) * (size_t)(m + 1));
        for (int i = 0; i < m; i++) shown[i] = pr_varint(r);
    }
    if (!r->err && state >= 0 && state <= 2) adv_recipe_book_apply(state, gui_open, filtering, ids, n, shown, m);
    g_net.recipe_book_packets++;
    free(ids);
    free(shown);
}

static void handle_use_bed(Game *g, PRead *r) {
    World *w = g->world;
    Player *p = g->player;
    int eid = pr_varint(r);
    int x, y, z;
    pr_position(r, &x, &y, &z);
    if (!r->err && p && eid == p->e.id) {
        /* EntityPlayer.trySleep on the client's own player: out of any vehicle, shrunk, into the bed */
        if (p->e.riding) entity_dismount(&p->e);
        entity_set_size(&p->e, 0.2f, 0.2f);
        BState bs = world_get_state(w, x, y, z);
        double fx = 0.5, fz = 0.5;
        if (world_get_chunk_if_loaded(w, x >> 4, z >> 4) && BS_ID(bs) == 26) {
            Facing f = (Facing)(bs_get(bs, &PROP_HFACING) + 2);
            fx = (double)(0.5f + (float)FACE_DX[f] * 0.4f);
            fz = (double)(0.5f + (float)FACE_DZ[f] * 0.4f);
        }
        entity_set_position(&p->e, (double)((float)x + (float)fx), (double)((float)y + 0.6875f), (double)((float)z + (float)fz));
        p->e.motionX = p->e.motionY = p->e.motionZ = 0.0;
        p->sleeping = 1; p->bed_x = x; p->bed_y = y; p->bed_z = z; p->sleep_timer = 0;
    }
    else if (!r->err) {
        /* handleUseBed -> EntityPlayer.trySleep on another player's client copy: shrunk to 0.2, put in the bed
         * (0.4 towards the head end when the bed is loaded), lying until SPacketAnimation 2 wakes it */
        Entity *o = world_entity_by_id(w, eid);
        ProfileName *pn = o && o->kind == ENT_PLAYER ? profile_of(eid) : NULL;
        if (pn) {
            if (o->riding) entity_dismount(o);
            entity_set_size(o, 0.2f, 0.2f);
            BState bs = world_get_state(w, x, y, z);
            int loaded = world_get_chunk_if_loaded(w, x >> 4, z >> 4) != NULL;
            double fx = 0.5, fz = 0.5;
            if (loaded && BS_ID(bs) == 26) {
                Facing f = (Facing)(bs_get(bs, &PROP_HFACING) + 2);
                fx = (double)(0.5f + (float)FACE_DX[f] * 0.4f);
                fz = (double)(0.5f + (float)FACE_DZ[f] * 0.4f);
            }
            entity_set_position(o, (double)((float)x + (float)fx), (double)((float)y + 0.6875f), (double)((float)z + (float)fz));
            o->motionX = o->motionY = o->motionZ = 0.0;
            pn->sleeping = 1;
            pn->bed_x = x; pn->bed_y = y; pn->bed_z = z;
        }
    }
}

static void handle_animation(Game *g, PRead *r) {
    Player *p = g->player;
    int eid = pr_varint(r);
    int anim = pr_u8(r);
    if (!r->err && p && eid == p->e.id && anim == 2 && p->sleeping) {
        /* EntityPlayer.wakeUpPlayer(false, false, false): full size, out at the bed's safe exit, and the
         * sleep timer at 100 so the dark overlay fades out over the next ten ticks */
        player_wake_up_ex(p, 0, 0);
    }
}

static void handle_entity_status(Game *g, PRead *r) {
    World *w = g->world;
    Player *p = g->player;
    int eid = pr_i32(r);
    int op = pr_i8(r);
    if (r->err || !p || eid != p->e.id) return;
    /* EntityPlayerSP / EntityPlayer / EntityLivingBase.handleStatusUpdate for the local player */
    if (op >= 24 && op <= 28) {
        /* setPermissionLevel: canUseCommandBlock (creative + level 2) reads it through allow_commands */
        g_net.permission_level = op - 24;
        if (w) w->info.allow_commands = g_net.permission_level >= 2;
    } else if (op == 22 || op == 23) {
        g_net.reduced_debug = op == 22;                            /* reducedDebugInfo gamerule */
    } else if (op == 9) {
        player_item_use_finished(p);                               /* onItemUseFinish */
    } else if (op == 35) {
        world_set_entity_state(&p->e, 35);                         /* totem: emitter, sound, item activation */
    } else if (!entity_net_living_status(&p->e, op)) {
        world_set_entity_state(&p->e, op);
    }
}

/* NetHandlerPlayClient's dispatch: one handle_<packet> per packet (above, and the longer ones earlier in the file).
 * A switch, not a table of function pointers: the handlers are static and inline into it. */
static void handle_play(Game *g, int id, PRead *r) {
    World *w = g->world;
    if (!w && id != SP_JOIN_GAME && id != SP_DISCONNECT && id != SP_KEEP_ALIVE && id != SP_CUSTOM_PAYLOAD &&
        id != SP_PLAYER_LIST_ITEM && id != SP_SERVER_DIFFICULTY && id != SP_PLAYER_LIST_HEADER_FOOTER && id != SP_BOSS_BAR &&
        id != SP_CHAT && id != SP_SCOREBOARD_OBJECTIVE && id != SP_UPDATE_SCORE && id != SP_DISPLAY_OBJECTIVE &&
        id != SP_TEAMS && id != SP_TAB_COMPLETE && id != SP_STATISTICS && id != SP_ADVANCEMENT_INFO &&
        id != SP_SELECT_ADVANCEMENT_TAB) {
        g_packet_unread = 1;
        return;   /* world-bound packet before Join Game */
    }
#ifdef NET_ENTITIES
    if (w && handle_entity_packet(g, id, r)) return;
#endif
    switch (id) {
    case SP_JOIN_GAME: handle_join_game(g, r); break;
    case SP_KEEP_ALIVE: handle_keep_alive(r); break;
    case SP_DISCONNECT: handle_disconnect(g, r); break;
    case SP_CHUNK_DATA: handle_chunk_data(g, r); break;
    case SP_UNLOAD_CHUNK: handle_unload_chunk(g, r); break;
    case SP_BLOCK_CHANGE: handle_block_change(g, r); break;
    case SP_MULTI_BLOCK_CHANGE: handle_multi_block_change(g, r); break;
    case SP_SPAWN_POSITION: handle_spawn_position(g, r); break;
    case SP_TIME_UPDATE: handle_time_update(g, r); break;
    case SP_PLAYER_POS_LOOK: handle_player_pos_look(g, r); break;
    case SP_PLAYER_ABILITIES: handle_player_abilities(g, r); break;
    case SP_HELD_ITEM_CHANGE: handle_held_item_change(g, r); break;
    case SP_SET_SLOT: handle_set_slot(g, r); break;
    case SP_WINDOW_ITEMS: handle_window_items(g, r); break;
    case SP_OPEN_WINDOW: handle_open_window(g, r); break;
    case SP_CLOSE_WINDOW: handle_close_window(g, r); break;
    case SP_WINDOW_PROPERTY: handle_window_property(g, r); break;
    case SP_CONFIRM_TRANSACTION: handle_confirm_transaction(r); break;
    case SP_UPDATE_HEALTH: handle_update_health(g, r); break;
    case SP_SET_EXPERIENCE: handle_set_experience(g, r); break;
    case SP_CHAT: handle_chat(g, r); break;
    case SP_EXPLOSION: handle_explosion(g, r); break;
    case SP_EFFECT: handle_effect(g, r); break;
    case SP_SOUND_EFFECT: handle_sound_effect(g, r); break;
    case SP_CUSTOM_SOUND: handle_custom_sound(g, r); break;
    case SP_PARTICLES: handle_particles(g, r); break;
    case SP_CHANGE_GAME_STATE: handle_change_game_state(g, r); break;
    case SP_RESPAWN: handle_respawn(g, r); break;
    case SP_BLOCK_ACTION: handle_block_action(g, r); break;
    case SP_BLOCK_BREAK_ANIM: handle_block_break_anim(g, r); break;
    case SP_UPDATE_TILE_ENTITY: handle_update_tile_entity(g, r); break;
    case SP_SIGN_EDITOR_OPEN: handle_sign_editor_open(g, r); break;
    case SP_COMBAT_EVENT: handle_combat_event(g, r); break;
    case SP_SERVER_DIFFICULTY: handle_server_difficulty(g, r); break;
    case SP_TITLE: handle_title(g, r); break;
    case SP_PLAYER_LIST_HEADER_FOOTER: handle_player_list_header_footer(r); break;
    case SP_PLAYER_LIST_ITEM: handle_player_list(r); break;
    case SP_BOSS_BAR: handle_boss_bar(r); break;
    case SP_WORLD_BORDER: handle_world_border(g, r); break;
    case SP_CUSTOM_PAYLOAD: handle_custom_payload(g, r); break;
    case SP_RESOURCE_PACK: handle_resource_pack_send(g, r); break;
    case SP_SCOREBOARD_OBJECTIVE: handle_scoreboard_objective(r); break;
    case SP_UPDATE_SCORE: handle_update_score(r); break;
    case SP_DISPLAY_OBJECTIVE: handle_display_objective(r); break;
    case SP_TEAMS: handle_teams(r); break;
    case SP_TAB_COMPLETE: handle_tab_complete(g, r); break;
    case SP_STATISTICS: handle_statistics(g, r); break;
    case SP_ADVANCEMENT_INFO: handle_advancement_info(g, r); break;
    case SP_SELECT_ADVANCEMENT_TAB: handle_select_advancement_tab(r); break;
    case SP_MAP: handle_map(g, r); break;
    case SP_CAMERA: handle_camera(g, r); break;
    case SP_COOLDOWN: handle_cooldown(g, r); break;
    case SP_SET_PASSENGERS: handle_set_passengers(g, r); break;
    case SP_ENTITY_ATTACH: handle_entity_attach(g, r); break;
    case SP_ENTITY_EFFECT: handle_entity_effect(g, r); break;
    case SP_REMOVE_ENTITY_EFFECT: handle_remove_entity_effect(g, r); break;
    case SP_ENTITY_PROPERTIES: handle_entity_properties(g, r); break;
    case SP_MOVE_VEHICLE: handle_move_vehicle(g, r); break;
    case SP_PLACE_GHOST_RECIPE: handle_place_ghost_recipe(g, r); break;
    case SP_RECIPE_BOOK: handle_recipe_book(r); break;
    case SP_USE_BED: handle_use_bed(g, r); break;
    case SP_ANIMATION: handle_animation(g, r); break;
    case SP_ENTITY_STATUS: handle_entity_status(g, r); break;
    default:
        break;   /* anything else of PLAY: ignored */
    }
}

/* ================================================================== walking player (EntityPlayerSP.onUpdateWalkingPlayer) */
static void update_walking_player(Game *g) {
    Player *p = g->player;
    Entity *e = &p->e;
    int sprint = e->sprinting != 0;
    if (sprint != g_net.server_sprint) {
        net_send_entity_action(sprint ? EA_START_SPRINTING : EA_STOP_SPRINTING);
        g_net.server_sprint = sprint;
    }
    int sneak = entity_is_sneaking(e) != 0;
    if (sneak != g_net.server_sneak) {
        net_send_entity_action(sneak ? EA_START_SNEAKING : EA_STOP_SNEAKING);
        g_net.server_sneak = sneak;
    }
    double dx = e->posX - g_net.last_x, dy = e->bb.minY - g_net.last_y, dz = e->posZ - g_net.last_z;
    double dyaw = (double)e->rotationYaw - g_net.last_yaw, dpitch = (double)e->rotationPitch - g_net.last_pitch;
    g_net.position_ticks++;
    int moved = dx * dx + dy * dy + dz * dz > 9.0E-4 || g_net.position_ticks >= 20;
    int rotated = dyaw != 0.0 || dpitch != 0.0;
    Buf b = {0};
    if (moved && rotated) {
        pw_f64(&b, e->posX); pw_f64(&b, e->bb.minY); pw_f64(&b, e->posZ);
        pw_f32(&b, e->rotationYaw); pw_f32(&b, e->rotationPitch); pw_bool(&b, e->onGround);
        send_packet(CP_PLAYER_POSITION_ROTATION, &b);
    } else if (moved) {
        pw_f64(&b, e->posX); pw_f64(&b, e->bb.minY); pw_f64(&b, e->posZ); pw_bool(&b, e->onGround);
        send_packet(CP_PLAYER_POSITION, &b);
    } else if (rotated) {
        pw_f32(&b, e->rotationYaw); pw_f32(&b, e->rotationPitch); pw_bool(&b, e->onGround);
        send_packet(CP_PLAYER_ROTATION, &b);
    } else if (g_net.prev_on_ground != e->onGround) {
        pw_bool(&b, e->onGround);
        send_packet(CP_PLAYER, &b);
    }
    if (moved) {
        g_net.last_x = e->posX; g_net.last_y = e->bb.minY; g_net.last_z = e->posZ;
        g_net.position_ticks = 0;
    }
    if (rotated) { g_net.last_yaw = e->rotationYaw; g_net.last_pitch = e->rotationPitch; }
    g_net.prev_on_ground = e->onGround;
    p->auto_jump_enabled = g_options.auto_jump;   /* autoJumpEnabled = gameSettings.autoJump, for the next move */
}

/* ================================================================== the decoder's checks (NettyPacketDecoder)
 * EnumConnectionState.getPacket answers null for an id the state does not have ("Bad packet id N"), and a packet
 * whose readPacketData left bytes behind is refused ("... was larger than I expected, found N bytes extra whilst
 * reading packet N"). Both are IOExceptions thrown inside the decoder, so ByteToMessageDecoder wraps them in a
 * DecoderException and NetworkManager.exceptionCaught closes the channel with disconnect.genericReason
 * "Internal Exception: " + that exception. The class names are the MCP ones (getSimpleName). */
static const char *const PLAY_PACKET_NAMES[] = {
    "SPacketSpawnObject", "SPacketSpawnExperienceOrb", "SPacketSpawnGlobalEntity", "SPacketSpawnMob", "SPacketSpawnPainting", "SPacketSpawnPlayer", "SPacketAnimation", "SPacketStatistics", "SPacketBlockBreakAnim", "SPacketUpdateTileEntity", "SPacketBlockAction", "SPacketBlockChange", "SPacketUpdateBossInfo", "SPacketServerDifficulty", "SPacketTabComplete", "SPacketChat", "SPacketMultiBlockChange", "SPacketConfirmTransaction", "SPacketCloseWindow", "SPacketOpenWindow", "SPacketWindowItems", "SPacketWindowProperty", "SPacketSetSlot", "SPacketCooldown", "SPacketCustomPayload", "SPacketCustomSound", "SPacketDisconnect", "SPacketEntityStatus", "SPacketExplosion", "SPacketUnloadChunk", "SPacketChangeGameState", "SPacketKeepAlive", "SPacketChunkData", "SPacketEffect", "SPacketParticles", "SPacketJoinGame", "SPacketMaps", "SPacketEntity", "S15PacketEntityRelMove", "S17PacketEntityLookMove", "S16PacketEntityLook", "SPacketMoveVehicle", "SPacketSignEditorOpen", "SPacketPlaceGhostRecipe", "SPacketPlayerAbilities", "SPacketCombatEvent", "SPacketPlayerListItem", "SPacketPlayerPosLook", "SPacketUseBed", "SPacketRecipeBook", "SPacketDestroyEntities", "SPacketRemoveEntityEffect", "SPacketResourcePackSend", "SPacketRespawn", "SPacketEntityHeadLook", "SPacketSelectAdvancementsTab", "SPacketWorldBorder", "SPacketCamera", "SPacketHeldItemChange", "SPacketDisplayObjective", "SPacketEntityMetadata", "SPacketEntityAttach", "SPacketEntityVelocity", "SPacketEntityEquipment", "SPacketSetExperience", "SPacketUpdateHealth", "SPacketScoreboardObjective", "SPacketSetPassengers", "SPacketTeams", "SPacketUpdateScore", "SPacketSpawnPosition", "SPacketTimeUpdate", "SPacketTitle", "SPacketSoundEffect", "SPacketPlayerListHeaderFooter", "SPacketCollectItem", "SPacketEntityTeleport", "SPacketAdvancementInfo", "SPacketEntityProperties", "SPacketEntityEffect"
};
#define PLAY_PACKET_COUNT ((int)(sizeof PLAY_PACKET_NAMES / sizeof PLAY_PACKET_NAMES[0]))
typedef char sc_play_packet_names_cover_every_id[PLAY_PACKET_COUNT == SP_COUNT ? 1 : -1];
static const char *const LOGIN_PACKET_NAMES[] = {"SPacketDisconnect", "SPacketEncryptionRequest", "SPacketLoginSuccess", "SPacketEnableCompression"};


static void decoder_bad_id(Game *g, int id) {
    char msg[160];
    net_bad_packet_id_text(id, msg, sizeof msg);
    net_disconnect(g, msg);
}

/* a packet too short for what readPacketData reads: the decoder's DecoderException around what PacketBuffer threw */
static int decoder_short(Game *g, int id, const PRead *body) {
    char ex[320], msg[400];
    size_t id_len = (size_t)net_varint_size(id);
    /* NettyCompressionEncoder compresses a packet of threshold bytes or more; the inflated one is a heap buffer */
    int heap = g_net.conn.compression >= 0 && id_len + body->len >= (size_t)g_net.conn.compression;
    int kind = pr_exception_text(body, id_len, heap, ex, sizeof ex);
    if (!kind) return 0;
    snprintf(msg, sizeof msg, "Internal Exception: io.netty.handler.codec.DecoderException: %s", ex);
    net_disconnect(g, msg);
    return 1;
}

static void decoder_extra_bytes(Game *g, int state, int id, const char *name, size_t extra) {
    char msg[320];
    snprintf(msg, sizeof msg, "Internal Exception: io.netty.handler.codec.DecoderException: java.io.IOException: Packet %d/%d (%s) "
             "was larger than I expected, found %d bytes extra whilst reading packet %d", state, id, name, (int)extra, id);
    net_disconnect(g, msg);
}

/* ================================================================== tick */
/* The connector, then every packet that has arrived (Minecraft.runGameLoop runs all the tasks the Netty thread queued,
 * once per frame before the ticks). Called by the frame loop and at the start of net_tick. */
void net_poll(Game *g) {
    if (g_rp_refresh_pending) {
        g_rp_refresh_pending = 0;
        if (g_net_hooks.resources_reloaded) g_net_hooks.resources_reloaded(g);
    }
    if (g_net.state == NET_IDLE) return;
    g_net.game = g;
    if (g_net.state == NET_CONNECTING) {
        NetSocket s;
        char err[256];
        /* the handshake names the address the connector resolved (the SRV target and port when there is one) */
        int r = net_connector_poll(g_net.connector, &s, err, sizeof err, g_net.host, sizeof g_net.host, &g_net.port);
        if (r == 0) return;
        g_net.connector = NULL;
        if (r < 0) {
            char msg[512];
            snprintf(msg, sizeof msg, "%s: %s", tr("connect.failed", "Failed to connect to the server"), err);
            net_disconnect(g, msg);
            return;
        }
        net_conn_init(&g_net.conn, s);
        g_net.state = NET_LOGIN;
        g_net.state_time = g_net.last_packet_time = net_time();
        Buf b = {0};
        pw_varint(&b, NET_PROTOCOL_VERSION);
        fml_write_handshake_host(&b, g_net.host);   /* [fgmisc] C00Handshake: FML's marker when modded */
        pw_i16(&b, g_net.port);
        pw_varint(&b, 2);
        send_packet(0x00, &b);
        b = (Buf){0};
        pw_string(&b, g_net.username);
        send_packet(LOGIN_C_START, &b);
        set_status(g, tr("connect.authorizing", "Logging in..."));
    }
    for (;;) {
        int id;
        PRead body;
        int r = net_conn_recv(&g_net.conn, &id, &body);
        if (r == 0) break;
        if (r < 0) {
            char msg[512];
            /* NetworkManager.exceptionCaught: a ReadTimeoutException is "disconnect.timeout" */
            if (g_net.conn.timed_out) snprintf(msg, sizeof msg, "%s", tr("disconnect.timeout", "Timed out"));
            else snprintf(msg, sizeof msg, "%s", g_net.conn.error[0] ? g_net.conn.error : "Connection lost");
            net_disconnect(g, msg);
            return;
        }
        g_net.last_packet_time = net_time();
        NetState st = g_net.state;
        int count = st == NET_LOGIN ? 4 : PLAY_PACKET_COUNT;
        /* NettyPacketDecoder runs only in a socket's pipeline: provideLocalClient's LocalChannel hands Packet
         * objects across, so nothing on the pipe is ever decoded, too short or too long */
        int decoded = !g_net.conn.pipe;
        if (decoded && (id < 0 || id >= count)) { decoder_bad_id(g, id); return; }
        g_packet_unread = 0;
        if (st == NET_LOGIN) handle_login(g, id, &body);
        else handle_play(g, id, &body);
        if (g_net.state == NET_IDLE) return;
        if (decoded && body.err && !g_packet_unread && decoder_short(g, id, &body)) return;
        /* SPacketCustomPayload keeps whatever follows the channel as its data, so nothing is ever left over */
        if (decoded && !body.err && body.pos < body.len && !g_packet_unread && !(st == NET_PLAY && id == SP_CUSTOM_PAYLOAD)) {
            decoder_extra_bytes(g, st == NET_LOGIN ? 2 : 0, id, st == NET_LOGIN ? LOGIN_PACKET_NAMES[id] : PLAY_PACKET_NAMES[id],
                                body.len - body.pos);
            return;
        }
    }
}

void net_tick(Game *g) {
    if (g_net.state == NET_IDLE) return;
    net_poll(g);
    rp_download_poll(g);
    if (g_net.state == NET_IDLE || g_net.state == NET_CONNECTING) return;
#ifdef NET_ENTITIES
    /* WorldClient.updateEntities: interpolation / client animation of the server's entities (entity_net.c).
     * Runs here once per game tick, so run_tick must not also call world_tick_entities for a remote world.
     * Minecraft.runTick skips it (and the effect renderer) while the game is paused: the client halves of the
     * entities' ticks play sounds of their own - the dragon's wings, its growl - and kept replaying them on the
     * pause screen. is_game_paused is the previous tick's, as vanilla's isGamePaused is in runTick. */
    if (g_net.state == NET_PLAY && g->world && g->world->is_remote && g_net.done_loading_terrain && !g->is_game_paused) {
        entity_net_tick_remote(g->world);
        tick_emitters(g);
    }
#endif
    if (g_net.state == NET_PLAY && g->world && g->player && net_player_ready()) {
        Player *p = g->player;
        /* PlayerControllerMP.syncCurrentPlayItem */
        if (p->current_item != g_net.last_held_slot) {
            g_net.last_held_slot = p->current_item;
            net_send_held_item(p->current_item);
        }
        /* EntityPlayerSP.sendPlayerAbilities: every local change of isFlying (double jump, landing) */
        if ((p->is_flying != 0) != (g_net.server_flying != 0)) {
            g_net.server_flying = p->is_flying;
            net_send_player_abilities(p->is_flying);
        }
        if (p->e.riding) {
            /* EntityPlayerSP.onUpdate while riding: look + steering input every tick, the vehicle's position when this
             * player controls it; no position packets and no sprint / sneak entity actions */
            Buf b = {0};
            pw_f32(&b, p->e.rotationYaw); pw_f32(&b, p->e.rotationPitch); pw_bool(&b, p->e.onGround);
            send_packet(CP_PLAYER_ROTATION, &b);
            net_send_input(p->input.move_strafe, p->input.move_forward, p->input.jump, p->input.sneak);
            Entity *v = entity_net_steered_vehicle(&p->e);
            if (v) net_send_vehicle_move(v->posX, v->posY, v->posZ, v->rotationYaw, v->rotationPitch);
        } else {
            update_walking_player(g);
        }
    }
    if (g->world && g->world->is_remote) {
        if (g_net.title_ticks > 0) g_net.title_ticks--;
    }
    if (net_conn_flush(&g_net.conn) < 0 && g_net.state != NET_IDLE) {
        net_disconnect(g, g_net.conn.error[0] ? g_net.conn.error : "Connection lost");
        return;
    }
    /* ReadTimeoutHandler(30) is in the pipeline of a socket connection only (NetworkManager.createNetworkManagerAndConnect):
     * provideLocalClient's LocalChannel carries the packet handler and nothing else, so single player never times
     * out on silence. And silence is what a paused integrated server sends - IntegratedServer.tick does nothing but
     * its task queue while the game is paused, no keep-alive included - so with the socket's rule applied to the
     * pipe, thirty seconds on the pause menu (or a server tick stuck that long) ended the game with "Timed out". */
    /* With a network thread the silence is measured there (net_conn_start_reader); this is the login's. */
    if (!g_net.conn.pipe && !g_net.conn.reader && net_time() - g_net.last_packet_time > READ_TIMEOUT)
        net_disconnect(g, tr("disconnect.timeout", "Timed out"));
}

/* ================================================================== server list ping */
void net_status_free(NetServerStatus *s) {
    free(s->favicon_png);
    s->favicon_png = NULL;
    s->favicon_len = 0;
}

static int wait_packet(NetConn *c, int *id, PRead *body, double deadline) {
    for (;;) {
        int r = net_conn_recv(c, id, body);
        if (r != 0) return r;
        int left = (int)((deadline - net_time()) * 1000.0);
        if (left <= 0) { snprintf(c->error, sizeof c->error, "Timed out"); return -1; }
        net_sock_wait_readable(c->sock, left > 100 ? 100 : left);
    }
}

/* ServerPinger.tryCompatibilityPing: the pre-1.7 ping (0xFE 0x01 0xFA "MC|PingHost" with protocol 127, the host and
 * the port, strings as UTF-16BE with a char count); a 0xFF kick answer "\u00a71\0protocol\0version\0motd\0online\0max"
 * (split on NUL into at most 6 parts) fills the entry with version -1. Returns 1 when such an answer arrived. */
static int legacy_ping(const char *host, int port, int timeout_ms, NetServerStatus *out) {
    char err[256];
    NetSocket s = net_sock_connect(host, port, timeout_ms, err, sizeof err);
    if (s == NET_INVALID_SOCKET) return 0;
    net_sock_set_blocking(s, 0);
    Buf b = {0};
    pw_u8(&b, 254); pw_u8(&b, 1); pw_u8(&b, 250);
    static const char CH[] = "MC|PingHost";
    pw_i16(&b, (int)strlen(CH));
    for (const char *p = CH; *p; p++) pw_i16(&b, (unsigned char)*p);
    size_t hl = strlen(host);                     /* ServerAddress.getIP: the ASCII (IDN) host, one char per byte */
    pw_i16(&b, (int)(7 + 2 * hl));
    pw_u8(&b, 127);
    pw_i16(&b, (int)hl);
    for (size_t i = 0; i < hl; i++) pw_i16(&b, (unsigned char)host[i]);
    pw_i32(&b, port);
    size_t sent = 0;
    double deadline = net_time() + timeout_ms / 1000.0;
    while (sent < b.len && net_time() < deadline) {
        int n = net_sock_send(s, b.data + sent, b.len - sent);
        if (n < 0) break;
        sent += (size_t)n;
        if (n == 0) net_sleep_ms(5);
    }
    buf_free(&b);
    Buf in = {0};
    int ok = 0;
    while (sent && net_time() < deadline) {
        uint8_t tmp[4096];
        int n = net_sock_recv(s, tmp, sizeof tmp);
        if (n < 0) break;
        if (n == 0) { net_sock_wait_readable(s, 20); continue; }
        buf_push(&in, tmp, (size_t)n);
        if (in.len >= 3 && in.data[0] != 255) break;
        if (in.len >= 3 && in.len >= 3 + (size_t)((in.data[1] << 8 | in.data[2]) * 2)) { ok = 1; break; }
    }
    net_sock_close(s);
    if (!ok) { buf_free(&in); return 0; }
    /* UTF-16BE -> UTF-8, NUL separated fields */
    int chars = in.data[1] << 8 | in.data[2];
    char *txt = xmalloc((size_t)chars * 3 + 1);
    size_t o = 0;
    for (int i = 0; i < chars; i++) {
        unsigned cu = (unsigned)(in.data[3 + i * 2] << 8 | in.data[4 + i * 2]);
        if (cu >= 0xD800 && cu <= 0xDBFF && i + 1 < chars) {
            unsigned lo = (unsigned)(in.data[5 + i * 2] << 8 | in.data[6 + i * 2]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                unsigned cp = 0x10000 + ((cu - 0xD800) << 10) + (lo - 0xDC00);
                txt = xrealloc(txt, (size_t)chars * 3 + 8);
                txt[o++] = (char)(0xF0 | cp >> 18); txt[o++] = (char)(0x80 | ((cp >> 12) & 63));
                txt[o++] = (char)(0x80 | ((cp >> 6) & 63)); txt[o++] = (char)(0x80 | (cp & 63));
                i++;
                continue;
            }
        }
        if (cu == 0) txt[o++] = 1;                          /* field separator (a real NUL would end the C string) */
        else if (cu < 0x80) txt[o++] = (char)cu;
        else if (cu < 0x800) { txt[o++] = (char)(0xC0 | cu >> 6); txt[o++] = (char)(0x80 | (cu & 63)); }
        else { txt[o++] = (char)(0xE0 | cu >> 12); txt[o++] = (char)(0x80 | ((cu >> 6) & 63)); txt[o++] = (char)(0x80 | (cu & 63)); }
    }
    txt[o] = 0;
    buf_free(&in);
    char *part[6] = {0};
    int np = 0;
    char *p = txt;
    part[np++] = p;
    while (np < 6 && (p = strchr(p, 1)) != NULL) { *p++ = 0; part[np++] = p; }
    int good = np == 6 && !strcmp(part[0], "\xC2\xA7" "1");   /* the 6th part keeps any further separators */
    if (good) {
        for (char *q = part[5]; *q; q++) if (*q == 1) *q = 0;
        snprintf(out->version_name, sizeof out->version_name, "%s", part[2]);
        snprintf(out->motd, sizeof out->motd, "%s", part[3]);
        out->online = atoi(part[4]);                         /* MathHelper.getInt(s, -1) */
        out->max = atoi(part[5]);
        if (!part[4][0] || strspn(part[4], "-0123456789") != strlen(part[4])) out->online = -1;
        if (!part[5][0] || strspn(part[5], "-0123456789") != strlen(part[5])) out->max = -1;
        out->protocol = -1;
        out->legacy = 1;
        out->ping_ms = -1;
        out->error[0] = 0;
    }
    free(txt);
    return good;
}

int net_status_ping(const char *host, int port, int timeout_ms, NetServerStatus *out) {
    memset(out, 0, sizeof *out);
    out->protocol = -1;
    char err[256];
    /* ServerPinger.ping: ServerAddress.fromString, so a 25565 address goes through its SRV record, and the handshake
     * carries the resolved host and port */
    char rhost[256];
    snprintf(rhost, sizeof rhost, "%s", host);
    net_resolve_server_address(rhost, sizeof rhost, &port);
    host = rhost;
    double deadline = net_time() + timeout_ms / 1000.0;
    NetSocket s = net_sock_connect(host, port, timeout_ms, err, sizeof err);
    if (s == NET_INVALID_SOCKET) { snprintf(out->error, sizeof out->error, "%s", err); return 0; }
    NetConn c;
    net_conn_init(&c, s);
    Buf b = {0};
    pw_varint(&b, NET_PROTOCOL_VERSION);
    fml_write_handshake_host(&b, host);   /* [fgmisc] Forge's C00Handshake carries the marker on a ping too */
    pw_i16(&b, port);
    pw_varint(&b, 1);
    net_conn_send(&c, 0x00, b.data, b.len);
    buf_free(&b);
    net_conn_send(&c, STATUS_C_QUERY, NULL, 0);
    net_conn_flush_blocking(&c, timeout_ms);
    int id;
    PRead body;
    int ok = 0;
    if (wait_packet(&c, &id, &body, deadline) == 1 && id == STATUS_S_INFO) {
        char *json = pr_string_alloc(&body, 32767);
        JVal *v = json_parse(json);
        if (v && v->type == J_OBJ) {
            const JVal *desc = json_get(v, "description");
            if (desc) {
                char *m = net_text_format(desc);
                snprintf(out->motd, sizeof out->motd, "%s", m);
                free(m);
            }
            const JVal *players = json_get(v, "players");
            if (players) {
                out->online = (int)json_num(players, "online", 0);
                out->max = (int)json_num(players, "max", 0);
                const JVal *sample = json_get(players, "sample");
                if (sample && sample->type == J_ARR) {
                    size_t k = 0;
                    for (int i = 0; i < sample->count && k + 20 < sizeof out->player_sample; i++) {
                        const char *name = json_str(sample->items[i], "name", "");
                        k += (size_t)snprintf(out->player_sample + k, sizeof out->player_sample - k, "%s%s", i ? "\n" : "", name);
                    }
                }
            }
            const JVal *ver = json_get(v, "version");
            if (ver) {
                snprintf(out->version_name, sizeof out->version_name, "%s", json_str(ver, "name", ""));
                out->protocol = (int)json_num(ver, "protocol", -1);
            }
            const char *fav = json_str(v, "favicon", NULL);
            if (fav && !strncmp(fav, "data:image/png;base64,", 22)) out->favicon_png = net_base64_decode(fav + 22, &out->favicon_len);
            ok = 1;
        } else {
            snprintf(out->error, sizeof out->error, "Invalid server status response");
        }
        json_free(v);
        free(json);
    } else {
        snprintf(out->error, sizeof out->error, "%s", c.error[0] ? c.error : "Unexpected response");
    }
    if (!ok) {
        /* INetHandlerStatusClient.onDisconnect without a status: the compatibility ping for pre-1.7 servers */
        net_conn_close(&c);
        out->ok = legacy_ping(host, port, timeout_ms, out);
        return out->ok;
    }
    if (ok) {
        double t0 = net_time();
        b = (Buf){0};
        pw_i64(&b, (int64_t)(t0 * 1000.0));
        net_conn_send(&c, STATUS_C_PING, b.data, b.len);
        buf_free(&b);
        net_conn_flush_blocking(&c, timeout_ms);
        if (wait_packet(&c, &id, &body, deadline) == 1 && id == STATUS_S_PONG) out->ping_ms = (int64_t)((net_time() - t0) * 1000.0 + 0.5);
        else out->ping_ms = -1;
    }
    net_conn_close(&c);
    out->ok = ok;
    return ok;
}
