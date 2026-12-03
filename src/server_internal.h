/* server_internal.h - declarations shared by the server_*.c files (see server.h for the overview), and the server's
 * side of the engine the code that drives it reaches for: commands.c, dimension.c, entity.c, glue.c, maps.c,
 * spawner.c, the mod front ends (mods_net.c, mods_tiles.c, mod_lua*.c), the Forge layer and game.c (the client half
 * of mods.h's player dimension change) include it too. */
#ifndef SC_SERVER_INTERNAL_H
#define SC_SERVER_INTERNAL_H

#include "server.h"
#include "entity_internal.h"
#include "events.h"
#include "tile_tick.h"
#include "lang.h"

/* Every function another file calls is declared once, in its owner's header (util.h says so at its top): what the
 * server files use of the rest of the engine comes from the headers above, never from a prototype repeated here. */

/* ChatType */
enum { CHAT_CHAT = 0, CHAT_SYSTEM = 1, CHAT_GAME_INFO = 2 };

/* Block.BLOCK_STATE_IDS (id << 4 | meta) and Block.getStateId (id | meta << 12) */
int  sv_state_id(BState s);
int  sv_block_state_id(BState s);
int  sv_dim_index(int dim);
World *sv_world(int dim);                                      /* the server's world of a dimension (NULL: not open) */
World *sv_world_open(int dim);                                 /* opens it on demand (MinecraftServer.getWorld) */
void sv_tick_world(Game *g, World *w);                         /* MinecraftServer.updateTimeLightAndEntities, one world */
/* Teleporter.placeInPortal (dimension.c): finds or builds a portal in w and lines e up inside it */
void dimension_place_in_portal(World *w, Entity *e, float yaw);

/* NetHandlerPlayServer.sendPacket: sends b to sp (nothing for the host, whose conn is NULL) and frees b. The one
 * piece of logic vanilla puts here is applied too: an SPacketChat the client's EnumChatVisibility rejects is
 * dropped rather than sent. */
void sv_pkt(ServerPlayer *sp, int id, Buf *b);
extern void (*g_sv_track_changed_hook)(Entity *e, Entity *player, int added);   /* server_track.c */

/* ------------------------------------------------------------------ server_chunks.c (PlayerChunkMap) */
void sv_chunkmap_init(World *w, int view);
void sv_chunkmap_free(World *w);
void sv_chunkmap_add_player(ServerPlayer *sp);
void sv_chunkmap_remove_player(ServerPlayer *sp, World *w);
void sv_chunkmap_update_moving(ServerPlayer *sp);
int  sv_chunkmap_watching(ServerPlayer *sp, World *w, int cx, int cz);
int  sv_chunkmap_contains(World *w, int cx, int cz);
void sv_chunkmap_queue_unwatched(World *w);   /* WorldServer.saveAllChunks: queue what no player's map holds */
void sv_queue_unwatched_chunks(void);         /* server_net.c: the same for every world (saveAllWorlds) */
void sv_chunkmap_set_view(World *w, int n);
void sv_chunkmap_block_changed(World *w, int x, int y, int z);
void sv_chunkmap_send_to_watchers(World *w, int cx, int cz, int id, const Buf *b);
void sv_chunkmap_tick(World *w, double gen_budget_seconds);
void sv_bus_yield(void);                                       /* server_net.c: between two chunks, see there */
int  sv_chunkmap_tick_chunks(World *w, Chunk ***out);        /* PlayerChunkMap.getChunkIterator (malloc'd list) */
int  sv_chunkmap_player_count(World *w);
/* the players watching chunk cx cz (PlayerChunkMapEntry), at most max of them copied to out: their count, -1 when the
 * chunk has no entry; *sent = PlayerChunkMapEntry.isSentToPlayers */
int  sv_chunkmap_entry_players(World *w, int cx, int cz, int *sent, ServerPlayer **out, int max);
void sv_write_chunk_packet(Buf *b, World *w, Chunk *c, int mask);
void sv_chunk_packet_thread_exit(void);   /* the thread's packet buffer (sv_write_chunk_packet), freed */
Nbt *sv_tile_update_tag(const Nbt *te);
int  sv_tile_update_packet(Buf *b, World *w, int x, int y, int z);
void sv_send_block_change(ServerPlayer *sp, World *w, int x, int y, int z);
void sv_send_command_block_update(ServerPlayer *sp, World *w, int x, int y, int z);   /* displayGuiCommandBlock */

/* ------------------------------------------------------------------ server_track.c (EntityTracker) */
void sv_track_init(World *w);
void sv_track_free(World *w);
void sv_track_tick(World *w);                                  /* EntityTracker.tick (+ new / removed entities) */
void sv_track_player_added(ServerPlayer *sp);                  /* track(player) */
void sv_track_player_removed(ServerPlayer *sp, World *w);      /* untrack + removePlayerFromTrackers */
void sv_track_entity_removed(World *w, Entity *e);             /* World.onEntityRemoved (entity.c, before the free) */
void sv_track_entity_added(World *w, Entity *e);               /* World.onEntityAdded (entity.c, as it joins) */
void sv_track_chunk_sent(ServerPlayer *sp, World *w, int cx, int cz);   /* sendLeashedEntitiesInChunk */
/* the Forge layer's EntityTracker / EntityTrackerEntry views (server_track.c) and PlayerChunkMap ops (server_chunks.c) */
int  sv_track_ids(World *w, int *out, int max);
int  sv_track_watchers(World *w, int id, int *out, int max);
int  sv_track_player_op(World *w, int id, ServerPlayer *sp, int op);
void sv_chunkmap_op(World *w, int op, int cx, int cz, ServerPlayer *sp);
void sv_track_send_to_tracking(Entity *e, int id, const Buf *b, int and_self);
int  sv_track_is_tracking(ServerPlayer *sp, Entity *e);
void sv_track_update_visibility(ServerPlayer *sp);             /* updateVisibility */
void sv_player_potion_metadata(Entity *player);               /* EntityPlayerMP.updatePotionMetadata (potion.c hook) */
extern void (*g_player_potion_metadata_hook)(Entity *player);
void sv_track_set_view(World *w, int view);
void sv_track_flush_removals(ServerPlayer *sp);                /* EntityPlayerMP.entityRemoveQueue */
/* entity packets */
void sv_write_metadata(Buf *b, Entity *e, int all);            /* EntityDataManager entries + 0xFF */
void sv_write_equipment(Buf *b, Entity *e, int slot);
void sv_write_effect(Buf *b, int entity_id, int potion, int amplifier, int duration, int ambient, int particles);
void sv_write_passengers(Buf *b, Entity *e);
int  sv_entity_status(Entity *e, int status);                  /* WorldServer.setEntityState -> SPacketEntityStatus */
void sv_entity_animation(Entity *e, int anim, int and_self);   /* SPacketAnimation */

/* ------------------------------------------------------------------ server_send.c (clientbound packets) */
void sv_send_join_game(ServerPlayer *sp);
void sv_send_brand(ServerPlayer *sp);
void sv_send_difficulty(ServerPlayer *sp);
void sv_send_abilities(ServerPlayer *sp);
void sv_send_held_item(ServerPlayer *sp);
void sv_send_entity_status_self(ServerPlayer *sp, int status);
void sv_send_time(ServerPlayer *sp, World *w);
void sv_send_spawn_position(ServerPlayer *sp, World *w);
void sv_send_game_state(ServerPlayer *sp, int reason, float value);
/* WorldServer.updateWeather's packets, after world_tick has moved w's rain and thunder strengths */
void sv_weather_broadcast(World *w);
uint32_t sv_identity_hash(void);   /* server_net.c: a System.identityHashCode-shaped value for a log line */
void sv_send_world_border_init(ServerPlayer *sp);
void sv_write_world_border(Buf *b, WorldBorder *wb, int action);   /* SPacketWorldBorder.writePacketData */
void sv_world_border_changed(World *w, int what, double a, double v, int64_t l);   /* the overworld border's listeners */
void sv_send_health(ServerPlayer *sp);
void sv_send_experience(ServerPlayer *sp);
void sv_send_respawn(ServerPlayer *sp, int dim, World *w);
void sv_send_player_list_add(ServerPlayer *to, ServerPlayer *who);
void sv_send_player_list_remove(ServerPlayer *to, ServerPlayer *who);
void sv_send_player_list_gamemode(ServerPlayer *to, ServerPlayer *who);
void sv_broadcast_player_list_latency(void);
void sv_send_effects(ServerPlayer *sp);
void sv_sync_boss_bars(ServerPlayer *sp);                        /* BossInfoServer: wither, ender dragon */
void sv_sync_effects(ServerPlayer *sp);
void sv_wake_player(ServerPlayer *sp, int immediately, int set_spawn);   /* EntityPlayerMP.wakeUpPlayer */
void sv_broadcast_time(void);                    /* SPacketTimeUpdate to every player, for its own world */
void sv_send_title(ServerPlayer *sp, int action, const char *json, int fade_in, int stay, int fade_out);
void sv_send_sound(ServerPlayer *sp, int sound_id, int category, double x, double y, double z, float vol, float pitch);
void sv_send_custom_sound(ServerPlayer *sp, const char *name, int category, double x, double y, double z, float vol, float pitch);
void sv_send_effect_packet(ServerPlayer *sp, int type, int x, int y, int z, int data, int global);
void sv_send_particles(ServerPlayer *sp, int type, int long_distance, double x, double y, double z, float ox, float oy, float oz, float speed, int count, const int *args, int nargs);
/* WorldServer.spawnParticle([player,] type, longDistance, x, y, z, count, dx, dy, dz, speed, args) */
void sv_world_particles(World *w, ServerPlayer *only, int type, int long_distance, double x, double y, double z, int count,
                        double dx, double dy, double dz, double speed, int param);
int  sv_particles_in_reach(const ServerPlayer *sp, int long_distance, double x, double y, double z);
void sv_send_resource_pack(ServerPlayer *sp, const char *url, const char *hash);
void sv_send_scoreboard(ServerPlayer *sp);
void sv_flush_advancements(ServerPlayer *sp);                  /* PlayerAdvancements.flushDirty */
void sv_send_recipe_book(ServerPlayer *sp);
void sv_send_statistics(ServerPlayer *sp);
int  sv_sound_id(const char *name);                            /* SoundEvent.REGISTRY id, -1 unknown */
void sv_send_all(int id, const Buf *b);                        /* PlayerList.sendPacketToAllPlayers (remote only) */
/* ServerWorldEventHandler: chains in front of the client's event hooks (events.h) so that the sounds, world
 * events and particles a world the server owns raises go out as packets to the players who should get them */
void sv_event_hooks_install(void);
void sv_event_hooks_remove(void);

/* ------------------------------------------------------------------ server_players.c (PlayerList) */
void sv_player_tick(ServerPlayer *sp);                         /* NetHandlerPlayServer.update + EntityPlayerMP.onUpdate */
void sv_player_sync(ServerPlayer *sp);                         /* onUpdateEntity's health / XP packets */
void sv_player_set_game_type(ServerPlayer *sp, int gt);        /* EntityPlayerMP.setGameType */
void sv_respawn(ServerPlayer *sp, int end_exit);               /* PlayerList.recreatePlayerEntity */
/* World.playerEntities.contains(player): sp's world is w and World.removeEntity has not taken it out (the End's exit
 * portal does, for as long as the credits run) */
int  sv_player_in_world(const ServerPlayer *sp, const World *w);
void sv_change_dimension(ServerPlayer *sp, int dim);           /* EntityPlayerMP.changeDimension */
void sv_change_dimension_ex(ServerPlayer *sp, int dim, int place);   /* place 0: no portal (a mod's ITeleporter) */
void sv_apply_pending_dimension_changes(void);                 /* the portals that fired during the world tick */
/* portal.h: through a seamless portal into another world, put exactly at pos with that look and motion (no loading
 * screen on a SlopCraft client); the entity variant answers the copy in the other world, NULL when it did not go */
void sv_portal_transfer_player(ServerPlayer *sp, World *to, const double pos[3], float yaw, float pitch,
                               const double motion[3]);
struct Entity *sv_portal_transfer_entity(struct Entity *e, World *to, const double pos[3], float yaw, float pitch,
                                         const double motion[3]);
void sv_player_update_moving(ServerPlayer *sp);                /* serverUpdateMovingPlayer */
void sv_mark_active(ServerPlayer *sp);
void sv_save_player(ServerPlayer *sp);
void sv_player_list_update_game_types(void);
int  sv_player_perm(ServerPlayer *sp);                         /* the op level used by canUseCommand */
void sv_broadcast_system_tr(const char *key, const char *color, int n, const char *const *args);

/* ChatAllowedCharacters.filterAllowedCharacters + the 30 character limit of MC|ItemName (server_play.c).
 * Returns 0 when the filtered name is longer than 30 characters, which vanilla answers by ignoring the payload. */
int sv_filter_item_name(const char *in, char *out, size_t n);

/* vehicles and spectating (server_play.c) */
void sv_send_move_vehicle(ServerPlayer *sp, Entity *e);        /* SPacketMoveVehicle */
void sv_capture_ridden(ServerPlayer *sp);                      /* NetHandlerPlayServer.update's lowestRiddenEnt */
void sv_set_spectating(ServerPlayer *sp, Entity *target);      /* EntityPlayerMP.setSpectatingEntity (NULL = self) */
void sv_spectate(ServerPlayer *sp, const uint8_t uuid[16]);    /* CPacketSpectate */
void sv_spectate_teleport(ServerPlayer *sp, Entity *target);   /* handleSpectate's move to the entity (server_players.c) */
void sv_spectator_tick(ServerPlayer *sp);

/* digging (server_play.c / server_send.c): PlayerInteractionManager.updateBlockRemoving, MinecraftServer.
 * isBlockProtected, and WorldServer.sendBlockBreakProgress's SPacketBlockBreakAnim to the other players */
void sv_dig_tick(ServerPlayer *sp);
int  sv_is_block_protected(ServerPlayer *sp, World *w, int x, int z);
void sv_send_block_break_progress(World *w, int breaker, int x, int y, int z, int progress);

/* ------------------------------------------------------------------ server_window.c (containers) */
void sv_window_init(ServerPlayer *sp);
void sv_window_free(ServerPlayer *sp);
void sv_window_tick(ServerPlayer *sp);                         /* detectAndSendChanges + canInteractWith */
void sv_window_click(ServerPlayer *sp, PRead *r);              /* CPacketClickWindow */
void sv_window_close(ServerPlayer *sp, int send);              /* closeScreen / closeContainer */
void sv_window_close_packet(ServerPlayer *sp);                 /* processCloseWindow: closeContainer, inventory too */
void sv_window_confirm(ServerPlayer *sp, int window, int action, int accepted);
void sv_window_creative(ServerPlayer *sp, int slot, ItemStack st);
void sv_window_enchant(ServerPlayer *sp, int window, int button);
void sv_window_send_all(ServerPlayer *sp);                     /* sendContainerToPlayer(inventoryContainer) */
void sv_window_open_block(ServerPlayer *sp, int x, int y, int z, int gui_kind);   /* g_client_hooks.open_container */
void sv_window_open_entity(ServerPlayer *sp, Entity *e, int gui_kind);
void sv_window_trade_select(ServerPlayer *sp, int index);
void sv_window_beacon(ServerPlayer *sp, int primary, int secondary);
void sv_window_item_name(ServerPlayer *sp, const char *name);
void sv_window_place_recipe(ServerPlayer *sp, int window, int recipe, int make_all);
int  sv_window_id(ServerPlayer *sp);                           /* openContainer.windowId */
/* chains the server in front of g_client_hooks.open_container (and takes itself back out again) */
void sv_window_hooks_install(void);
void sv_window_hooks_remove(void);
/* brackets player_load / player_save of a remote player: its InventoryEnderChest is swapped into the single-player
 * global gui_containers.c keeps, so "EnderItems" round-trips per player instead of clobbering the host's */
ItemStack *sv_window_ender_items(ServerPlayer *sp);   /* this player's 27 InventoryEnderChest slots */
void sv_window_ender_bind(ServerPlayer *sp);
void sv_window_ender_unbind(ServerPlayer *sp);

/* ------------------------------------------------------------------ server_progress.c
 * statistics, advancements, the recipe book and the scoreboard of a player the server serves.  The four senders
 * declared above (sv_send_statistics / sv_flush_advancements / sv_send_recipe_book / sv_send_scoreboard) live
 * there too. */
void sv_progress_load(ServerPlayer *sp);                       /* stats/<uuid>.json + advancements/<uuid>.json */
void sv_progress_save(ServerPlayer *sp);
void sv_progress_write_nbt(ServerPlayer *sp, Nbt *tag);        /* the "recipeBook" compound of the player NBT */
void sv_progress_read_nbt(ServerPlayer *sp, const Nbt *tag);
void sv_progress_join(ServerPlayer *sp);                       /* the advancement / recipe book / scoreboard sync */
void sv_progress_tick(ServerPlayer *sp);                       /* the per-tick statistics and advancement triggers */
void sv_progress_flush_recipes(ServerPlayer *sp);
void sv_frame_maps(World *w, Entity *frame);                   /* [items] a framed map's updates for the world's players */
void sv_send_maps(ServerPlayer *sp);                           /* SPacketMaps for the filled maps this player holds */              /* SPacketRecipeBook ADD for what was just unlocked */
void sv_select_advancement_tab(ServerPlayer *sp, const char *id);   /* setSelectedTab -> SPacketSelectAdvancementsTab */
void sv_recipe_info(ServerPlayer *sp, int shown, const char *recipe, int gui_open, int filtering);
void sv_recipe_info_by_id(ServerPlayer *sp, int registry_id);  /* CPacketRecipeInfo SHOWN (markSeen) */
void sv_send_place_ghost_recipe(ServerPlayer *sp, int window, int registry_id);
int  sv_recipe_index_of_id(int registry_id);                   /* CraftingManager.REGISTRY id -> recipe index, -1 */
void sv_save_level_data(void);                                 /* WorldServer.saveLevel: maps and the scoreboard */
void sv_scoreboard_hooks_install(void);                        /* ServerScoreboard's broadcast points */
void sv_scoreboard_hooks_remove(void);

/* ------------------------------------------------------------------ server_props.c */
void sv_props_defaults(ServerProps *p);
int  sv_props_load(ServerProps *p, const char *path);          /* reads and (re)writes server.properties */
int  sv_eula_check(const char *dir);
void sv_eula_create(const char *dir);   /* ServerEula.createEULAFile */
void sv_userlists_load(void);
void sv_userlist_save(ServerUserList *l);
ServerUser *sv_userlist_find(ServerUserList *l, const char *uuid, const char *name);
ServerUser *sv_userlist_add(ServerUserList *l);
int  sv_userlist_remove(ServerUserList *l, ServerUser *u);
void sv_usercache_add(const char *name, const char *uuid);
void sv_usercache_load(void);   /* PlayerProfileCache's constructor (both servers) */
void sv_userlists_free(void);   /* server_stop: the five lists' storage, before g_server is cleared */
int  sv_usercache_lookup(const char *name, char uuid[37], char real_name[17]);
int  sv_is_banned(const char *uuid, const char *name, char *reason, size_t n);
int  sv_is_ip_banned(const char *ip, char *reason, size_t n);

/* ------------------------------------------------------------------ server_lan.c */
int  sv_lan_start(const char *motd, int port);
void sv_lan_stop(void);
/* ThreadLanServerPing.getPingResponse: "[MOTD]<motd>[/MOTD][AD]<port>[/AD]", the exact bytes sent to the group */
int  sv_lan_ping_response(const char *motd, const char *ad, char *out, size_t n);

/* ------------------------------------------------------------------ server_commands.c */
void sv_commands_register(void);                               /* dedicated server commands */
void sv_console_command(const char *line);
/* PlayerList.allowUserToConnect: the ban lists, the whitelist and the player limit. Returns NULL when the player
 * may join, or the disconnect reason as a JSON text component (the caller frees it). */
char *sv_allow_user_to_connect(const char *name, const char *uuid, const char *ip);
/* kicks a player by name; 0 when nobody is called that (the host of a LAN world cannot be kicked) */
int  sv_kick_player(const char *name, const char *json_reason);

/* dimension.c */
int dimension_place_in_existing_portal(World *w, Entity *e, float yaw);
int dimension_make_portal(World *w, Entity *e);   /* Teleporter.makePortal alone: 1 */
/* Teleporter.removeStalePortalLocations(getTotalWorldTime()), from WorldServer.tick (sv_tick_world) */
void dimension_remove_stale_portals(World *w, int64_t world_time);
/* w's Teleporter.destinationCoordinateCache entry for an arrival at block column (x, z): 1 and the portal block */
int dimension_portal_cached(World *w, int x, int z, int *px, int *py, int *pz);

/* server_send.c */
void sv_send_open_book(ServerPlayer *sp, int hand, int resolved_main);

/* server_track.c */
int sv_entity_collect(Entity *collector, Entity *item, int amount);

#endif
