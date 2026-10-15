/* Events - the engine's event bus (src/mods.h, mods_fire) as Forge's: every event the engine fires for the Lua API
 * is posted on MinecraftForge.EVENT_BUS as the Forge event it stands for, at the point Forge fires it, and what a
 * Forge handler does to it - cancel it, change the damage - goes back to the engine. forge_ext.c listens on the
 * engine's bus for all of them and calls fire(); the results come back through the return value (1 = cancelled),
 * amount and replacement.
 *
 * The tick is Forge's family of tick events: ClientTickEvent and ServerTickEvent bracket the tick, and inside them
 * every server world gets WorldTickEvent and every player PlayerTickEvent, START before the tick and END after. */
package slopcraft.forge;

import net.minecraft.block.state.IBlockState;
import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.item.EntityItem;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.util.DamageSource;
import net.minecraft.util.EntityDamageSource;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.EnumHand;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.World;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.eventhandler.Event;
import net.minecraftforge.fml.common.gameevent.InputEvent;
import net.minecraftforge.fml.common.gameevent.PlayerEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;
import net.minecraftforge.fml.relauncher.Side;

public final class Events {
    private Events() {}

    /* mods.h MOD_EV_* */
    static final int TICK = 0, BLOCK_BREAK = 1, BLOCK_PLACE = 2, PLAYER_JOIN = 3, CHAT = 4, PLAYER_LEAVE = 5,
        PLAYER_RESPAWN = 6, DIMENSION_CHANGE = 7, ENTITY_DEATH = 8, ENTITY_HURT = 9, ENTITY_SPAWN = 10, ITEM_USE = 11,
        BLOCK_INTERACT = 12, ATTACK_ENTITY = 13, ITEM_PICKUP = 14, ITEM_CRAFTED = 15, ITEM_SMELTED = 16,
        EXPLOSION = 17, COMMAND = 18, SERVER_START = 19, SERVER_STOP = 20, KEY_INPUT = 21, WORLD_LOAD = 22,
        WORLD_SAVE = 23, WORLD_UNLOAD = 24, CHUNK_WATCH = 25, ENTITY_ATTACKED = 26, SERVER_TICK = 27, WORLD_TICK = 28;

    /** the hurt event's amount, after the handlers (read back by forge_ext.c) */
    static float amount;
    /** a chat message a handler replaced, or null */
    static String replacement;
    /** the chat line a ServerChatEvent handler replaced (setComponent), as JSON, or null (read back by forge_ext.c) */
    static String component;
    /** the engine's event came cancelled (a Lua listener before this one cancelled it), and a handler un-cancelled it */
    private static boolean arrivedCancelled, uncancelled;

    static boolean post(Event e) {
        try {
            // as on Forge's bus: an event cancelled before it gets here reaches only the handlers that receive
            // cancelled events (EventBus checks isCanceled against each handler's receiveCanceled)
            boolean pre = arrivedCancelled && e.isCancelable();
            if (pre) e.setCanceled(true);
            boolean r = MinecraftForge.EVENT_BUS.post(e);
            if (pre && !e.isCanceled()) uncancelled = true;
            return r;
        } catch (Throwable t) {
            Host.log(1, "forge: a handler of " + e.getClass().getName() + " failed: " + t);
            Host.logThrowable(t);
            return false;
        }
    }

    /** a RightClickBlock's useBlock (1) / useItem (2) DENY, shifted into fire's answer */
    private static int denied;

    /** a LeftClickBlock's DENYs (GameEvents), as RightClickBlock's */
    static void deny(int d) { denied |= d; }

    /** The events from MOD_EV_LIVING_UPDATE on (GameEvents), with the fields they add: the same answer as fire's,
     *  and what the handlers changed in GameEvents' out fields. */
    static int fireEx(int type, int dim, boolean remote, int entity, int other, int x, int y, int z, int i0, int i1,
                      int i2, String s0, String s1, float f0, float f1, double d0, double d1, double d2, byte[] stacks,
                      int[] list, int[] ents, String[] lines, boolean cancelled) {
        boolean outerIn = arrivedCancelled, outerUn = uncancelled;
        arrivedCancelled = cancelled;
        uncancelled = false;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        int outerDenied = denied;
        denied = 0;
        try {
            boolean c = GameEvents.dispatch(type, Peers.world(dim, remote), remote, entity, other, x, y, z, i0, i1, i2, s0,
                                            s1, f0, f1, d0, d1, d2, stacks, list, ents, lines);
            return (c ? 1 : uncancelled ? 2 : 0) | (denied << 2);
        } catch (Throwable t) {
            Host.log(1, "forge: posting event " + type + " failed: " + t);
            Host.logThrowable(t);
            return 0;
        } finally {
            arrivedCancelled = outerIn;
            uncancelled = outerUn;
            denied = outerDenied;
            Host.setLogicalServer(saved);
        }
    }

    /** 1 when the event is cancelled after the handlers, 2 when it came cancelled and a handler un-cancelled it;
     *  above that (shifted by 2) what a RightClickBlock handler denied: 1 the block's activation, 2 the item's use */
    static int fire(int type, int dim, boolean remote, int entity, int other, int x, int y, int z, int i0, int i1,
                    String s0, String s1, float f0, boolean cancelled) {
        amount = f0;
        replacement = null;
        component = null;
        boolean outerIn = arrivedCancelled, outerUn = uncancelled;     // an event a handler's code set off, inside one
        arrivedCancelled = cancelled;
        uncancelled = false;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        int outerDenied = denied;
        denied = 0;
        try {
            boolean c = dispatch(type, dim, remote, entity, other, x, y, z, i0, i1, s0, s1, f0);
            return (c ? 1 : uncancelled ? 2 : 0) | (denied << 2);
        } catch (Throwable t) {
            Host.log(1, "forge: posting event " + type + " failed: " + t);
            Host.logThrowable(t);
            return 0;
        } finally {
            arrivedCancelled = outerIn;
            uncancelled = outerUn;
            denied = outerDenied;
            Host.setLogicalServer(saved);
        }
    }

    private static boolean dispatch(int type, int dim, boolean remote, int entity, int other, int x, int y, int z,
                                    int i0, int i1, String s0, String s1, float f0) {
        World w = Peers.world(dim, remote);
        switch (type) {
        case TICK:
            tick(i0 == 0 ? TickEvent.Phase.START : TickEvent.Phase.END);
            return false;
        case SERVER_TICK:
            serverTick(i0 == 0 ? TickEvent.Phase.START : TickEvent.Phase.END);
            return false;
        case WORLD_TICK:
            if (w != null && !remote) worldTick(i0 == 0 ? TickEvent.Phase.START : TickEvent.Phase.END, w);
            return false;
        case BLOCK_BREAK: {
            Entity e = entity >= 0 ? Peers.view(w, entity) : null;
            if (!(e instanceof EntityPlayer)) return false;
            BlockPos pos = new BlockPos(x, y, z);
            IBlockState st = stateOf(i0);
            return post(new net.minecraftforge.event.world.BlockEvent.BreakEvent(w, pos, st, (EntityPlayer) e));
        }
        case BLOCK_PLACE: {
            Entity e = entity >= 0 ? Peers.view(w, entity) : null;
            if (!(e instanceof EntityPlayer)) return false;
            BlockPos pos = new BlockPos(x, y, z);
            net.minecraftforge.common.util.BlockSnapshot snap = net.minecraftforge.common.util.BlockSnapshot.getBlockSnapshot(w, pos);
            return post(new net.minecraftforge.event.world.BlockEvent.PlaceEvent(snap, w.getBlockState(pos.down()), (EntityPlayer) e, EnumHand.MAIN_HAND));
        }
        case PLAYER_JOIN: {
            EntityPlayer p = playerNamed(s0);
            if (p != null) post(new PlayerEvent.PlayerLoggedInEvent(p));
            return false;
        }
        case PLAYER_LEAVE: {
            EntityPlayer p = entity >= 0 ? Peers.player(w, entity) : playerNamed(s0);
            if (p != null) post(new PlayerEvent.PlayerLoggedOutEvent(p));
            if (p != null) Net.forgetPlayer(p.sc_id);
            return false;
        }
        case PLAYER_RESPAWN: {
            EntityPlayer p = entity >= 0 ? Peers.player(w, entity) : playerNamed(s0);
            if (p != null) post(new PlayerEvent.PlayerRespawnEvent(p, i0 != 0));
            return false;
        }
        case DIMENSION_CHANGE: {
            EntityPlayer p = entity >= 0 ? Peers.player(Peers.world(i1, remote), entity) : playerNamed(s0);
            if (p != null) post(new PlayerEvent.PlayerChangedDimensionEvent(p, i0, i1));
            return false;
        }
        case CHAT: {
            EntityPlayer p = playerNamed(s0);
            if (!(p instanceof EntityPlayerMP) || s1 == null) return false;
            net.minecraft.util.text.ITextComponent c = new net.minecraft.util.text.TextComponentTranslation("chat.type.text", p.getDisplayName(), s1);
            String was = net.minecraft.util.text.ITextComponent.Serializer.componentToJson(c);
            net.minecraftforge.event.ServerChatEvent ev = new net.minecraftforge.event.ServerChatEvent((EntityPlayerMP) p, s1, c);
            if (post(ev)) return true;
            // ForgeHooks.onServerChatEvent hands NetHandlerPlayServer the event's component, whatever a handler made
            // of it: a new one (setComponent), the same one changed in place, or null - which broadcasts nothing
            net.minecraft.util.text.ITextComponent now = ev.getComponent();
            if (now == null) return true;
            String json = net.minecraft.util.text.ITextComponent.Serializer.componentToJson(now);
            if (now != c || !json.equals(was)) component = json;
            return false;
        }
        case ENTITY_DEATH:
        case ENTITY_ATTACKED:
        case ENTITY_HURT: {
            Entity e = Peers.view(w, entity);
            if (!(e instanceof EntityLivingBase)) return false;
            Entity src = other >= 0 ? Peers.view(w, other) : null;
            // i1: the immediate source's id + 1 - an arrow shot by src makes it EntityDamageSourceIndirect, as vanilla's
            // DamageSource.causeArrowDamage (Twilight Forest's ender bow swaps the shooter with what its arrow hit)
            Entity imm = i1 > 0 && i1 - 1 != other ? Peers.view(w, i1 - 1) : null;
            String dn = s0 == null ? "generic" : s0;
            DamageSource ds = imm != null ? new net.minecraft.util.EntityDamageSourceIndirect(dn, imm, src)
                            : src != null ? new EntityDamageSource(dn, src) : new DamageSource(dn);
            if (imm != null && imm instanceof net.minecraft.entity.projectile.EntityArrow) ds.setProjectile();
            if (type == ENTITY_DEATH) return post(new net.minecraftforge.event.entity.living.LivingDeathEvent((EntityLivingBase) e, ds));
            if (type == ENTITY_ATTACKED) {
                boolean c = post(new net.minecraftforge.event.entity.living.LivingAttackEvent((EntityLivingBase) e, ds, f0));
                if (Sim.TRACE) Host.log(0, "sim LivingAttackEvent " + e.getClass().getSimpleName() + " " + ds.getDamageType() + " " + f0 + (c ? " cancelled" : ""));
                return c;
            }
            net.minecraftforge.event.entity.living.LivingHurtEvent ev = new net.minecraftforge.event.entity.living.LivingHurtEvent((EntityLivingBase) e, ds, f0);
            boolean c = post(ev);
            amount = ev.getAmount();
            return c;
        }
        case ENTITY_SPAWN: {
            Entity e = Peers.view(w, entity);
            return e != null && post(new net.minecraftforge.event.entity.EntityJoinWorldEvent(e, w));
        }
        case ITEM_USE: {
            Entity e = Peers.view(w, entity);
            if (!(e instanceof EntityPlayer)) return false;
            return post(new net.minecraftforge.event.entity.player.PlayerInteractEvent.RightClickItem((EntityPlayer) e, i1 != 0 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND));
        }
        case BLOCK_INTERACT: {
            Entity e = Peers.view(w, entity);
            if (!(e instanceof EntityPlayer)) return false;
            BlockPos pos = new BlockPos(x, y, z);
            EnumFacing face = i1 >= 0 && i1 < 6 ? EnumFacing.byIndex(i1) : null;
            net.minecraftforge.event.entity.player.PlayerInteractEvent.RightClickBlock ev =
                new net.minecraftforge.event.entity.player.PlayerInteractEvent.RightClickBlock((EntityPlayer) e, EnumHand.MAIN_HAND, pos, face, new Vec3d(x + 0.5, y + 0.5, z + 0.5));
            boolean c = post(ev);
            if (ev.getUseBlock() == Event.Result.DENY) denied |= 1;
            if (ev.getUseItem() == Event.Result.DENY) denied |= 2;
            return c;
        }
        case ATTACK_ENTITY: {
            Entity e = Peers.view(w, entity), t = Peers.view(w, other);
            if (!(e instanceof EntityPlayer) || t == null) return false;
            return post(new net.minecraftforge.event.entity.player.AttackEntityEvent((EntityPlayer) e, t));
        }
        case ITEM_PICKUP: {
            Entity e = Peers.view(w, entity), it = Peers.view(w, other);
            if (!(e instanceof EntityPlayer) || !(it instanceof EntityItem)) return false;
            return post(new net.minecraftforge.event.entity.player.EntityItemPickupEvent((EntityPlayer) e, (EntityItem) it));
        }
        case ITEM_CRAFTED:
        case ITEM_SMELTED: {
            Entity e = Peers.view(w, entity);
            Item item = Registrar.javaItem(i0);
            if (!(e instanceof EntityPlayer) || item == null) return false;
            ItemStack st = new ItemStack(item, Math.max(1, i1));
            if (type == ITEM_CRAFTED) post(new PlayerEvent.ItemCraftedEvent((EntityPlayer) e, st, null));
            else post(new PlayerEvent.ItemSmeltedEvent((EntityPlayer) e, st));
            return false;
        }
        case EXPLOSION: {
            Entity e = entity >= 0 ? Peers.view(w, entity) : null;
            net.minecraft.world.Explosion ex = new net.minecraft.world.Explosion(w, e, x + 0.5, y + 0.5, z + 0.5, f0, false, true);
            return post(new net.minecraftforge.event.world.ExplosionEvent.Start(w, ex));
        }
        case COMMAND:
            return Commands.fireCommandEvent(s0, s1);
        case SERVER_START: {
            // FML's server lifecycle, in its order: about to start, starting (where a mod registers its commands), started
            net.minecraft.server.MinecraftServer s = Peers.server();
            ModLoader.dispatchAll(new net.minecraftforge.fml.common.event.FMLServerAboutToStartEvent(s));
            ModLoader.dispatchAll(new net.minecraftforge.fml.common.event.FMLServerStartingEvent(s));
            ModLoader.dispatchAll(new net.minecraftforge.fml.common.event.FMLServerStartedEvent());
            return false;
        }
        case SERVER_STOP:
            ModLoader.dispatchAll(new net.minecraftforge.fml.common.event.FMLServerStoppingEvent());
            ModLoader.dispatchAll(new net.minecraftforge.fml.common.event.FMLServerStoppedEvent());
            return false;
        case WORLD_LOAD:
            ChunkLoading.worldLoad(w);
            w.sc_initCapabilities();
            post(new net.minecraftforge.event.world.WorldEvent.Load(w));
            return false;
        case WORLD_SAVE:
            Peers.stopping(true);
            try {
                w.sc_saveData();
                ChunkLoading.worldSave(w);
                post(new net.minecraftforge.event.world.WorldEvent.Save(w));
            } finally {
                Peers.stopping(false);
            }
            return false;
        case CHUNK_WATCH: {
            // PlayerChunkMapEntry: the chunk's data went out to the player (IndustrialCraft sends its tiles' fields)
            Entity e = entity >= 0 ? Peers.view(w, entity) : null;
            if (!(e instanceof net.minecraft.entity.player.EntityPlayerMP)) return false;
            net.minecraft.util.math.ChunkPos pos = new net.minecraft.util.math.ChunkPos(x, z);
            net.minecraft.entity.player.EntityPlayerMP p = (net.minecraft.entity.player.EntityPlayerMP) e;
            post(i0 != 0 ? new net.minecraftforge.event.world.ChunkWatchEvent.Watch(pos, p)
                         : new net.minecraftforge.event.world.ChunkWatchEvent.UnWatch(pos, p));
            return false;
        }
        case WORLD_UNLOAD:
            Peers.stopping(true);
            try {
                ChunkLoading.worldUnload(w);
                post(new net.minecraftforge.event.world.WorldEvent.Unload(w));
            } finally {
                Peers.stopping(false);
            }
            return false;
        case KEY_INPUT:
            if (i0 < 0) post(new InputEvent.MouseInputEvent());
            else post(new InputEvent.KeyInputEvent());
            return false;
        }
        return false;
    }

    /* ------------------------------------------------------------------ ticks */

    /** Minecraft.world and Minecraft.player as the client has them now, for code that runs before the client's
     *  first tick in a world (a tile entity the first chunk brings, whose onLoad asks for the player) */
    public static void refreshClient() {
        net.minecraft.client.Minecraft mc = net.minecraft.client.Minecraft.getMinecraft();
        if (mc.player != null) return;
        int[] cp = Engine.clientPlayer();
        if (cp == null) return;
        World cw = Peers.world(cp[1], true);
        EntityPlayer p = Peers.player(cw, cp[0]);
        if (cw instanceof net.minecraft.client.multiplayer.WorldClient) mc.world = (net.minecraft.client.multiplayer.WorldClient) cw;
        if (p instanceof net.minecraft.client.entity.EntityPlayerSP) mc.player = (net.minecraft.client.entity.EntityPlayerSP) p;
    }

    /** Minecraft.world and Minecraft.player as the client has them now, before a packet of a mod's is handled: the
     *  engine's client may have changed dimension since the last tick (as vanilla's handleRespawn switches the world
     *  before the next packet is read), and a handler looks its world up by dimension (IndustrialCraft's block
     *  updates after a portal) */
    public static void syncClient() {
        net.minecraft.client.Minecraft mc = net.minecraft.client.Minecraft.getMinecraft();
        int[] cp = Engine.clientPlayer();
        if (cp == null) return;
        World cw = Peers.world(cp[1], true);
        if (!(cw instanceof net.minecraft.client.multiplayer.WorldClient) || mc.world == cw) return;
        mc.world = (net.minecraft.client.multiplayer.WorldClient) cw;
        EntityPlayer p = Peers.player(cw, cp[0]);
        if (p instanceof net.minecraft.client.entity.EntityPlayerSP) mc.player = (net.minecraft.client.entity.EntityPlayerSP) p;
    }

    /** the client is in a world: NetHandlerPlayClient.handleJoinGame has been "handled" for it (a coremod's hook) */
    private static boolean joined;

    /** the client's connection as vanilla's sees the world joined and left: handleJoinGame once the client's world
     *  and player are there, cleanup when it has none again - for the coremod hooks on them (Xaero's minimap) */
    private static void connection(net.minecraft.client.Minecraft mc, boolean inWorld) {
        if (inWorld == joined) return;
        joined = inWorld;
        net.minecraft.client.network.NetHandlerPlayClient h = mc.getConnection();
        if (h == null) return;
        try {
            if (!inWorld) { h.cleanup(); return; }
            net.minecraft.world.storage.WorldInfo wi = mc.world.getWorldInfo();
            h.handleJoinGame(new net.minecraft.network.play.server.SPacketJoinGame(mc.player.getEntityId(), wi.getGameType(),
                wi.isHardcoreModeEnabled(), mc.world.provider.getDimension(), mc.world.getDifficulty(), 8, wi.getTerrainType(), false));
        } catch (Throwable t) {
            Host.log(1, "forge: the client's connection " + (inWorld ? "joining" : "leaving") + " its world: " + t);
        }
    }

    private static void tick(TickEvent.Phase phase) {
        net.minecraft.client.Minecraft mc = net.minecraft.client.Minecraft.getMinecraft();
        if (phase == TickEvent.Phase.START && mc.gameSettings != null) mc.gameSettings.sc_refresh();
        if (phase == TickEvent.Phase.START) mc.sc_refreshFocus();
        // the client: its tick, its world, its player
        Host.setLogicalServer(false);
        if (phase == TickEvent.Phase.START) Engine.runResourceReload();
        Guis.flushPending();
        if (phase == TickEvent.Phase.END) {
            net.minecraft.client.particle.ParticleManager pm = mc.effectRenderer;
            if (pm != null && !Engine.gamePaused()) pm.updateEffects();
            // Minecraft.runTick's mcSoundHandler.update(): the mods' sounds' SoundManager tick
            if (!Engine.gamePaused()) net.minecraft.client.audio.SoundHandler.sc_instance().update();
        }
        if (phase == TickEvent.Phase.START) mc.sc_tick();       // Minecraft.objectMouseOver, as the frame before left it
        post(new TickEvent.ClientTickEvent(phase));
        int[] cp = Engine.clientPlayer();
        if (cp != null) {
            World cw = Peers.world(cp[1], true);
            EntityPlayer p = Peers.player(cw, cp[0]);
            // Minecraft.world / Minecraft.player: what the client is in, as mods read them every frame
            if (cw instanceof net.minecraft.client.multiplayer.WorldClient) mc.world = (net.minecraft.client.multiplayer.WorldClient) cw;
            if (p instanceof net.minecraft.client.entity.EntityPlayerSP) mc.player = (net.minecraft.client.entity.EntityPlayerSP) p;
            if (phase == TickEvent.Phase.START) connection(mc, mc.world != null && mc.player != null);
            if (phase == TickEvent.Phase.START) cw.sc_refreshPlayers();
            // no WorldTickEvent for the client's world: FML posts it for the server's worlds only (Side.SERVER),
            // and mods count on that (Valkyrien Skies throws on a client one)
            if (phase == TickEvent.Phase.START) cw.sc_tickWeatherEffects();
            if (p != null) {
                if (phase == TickEvent.Phase.START) Items.tickInventory(p);
                post(new TickEvent.PlayerTickEvent(phase, p));
            }
        } else {
            connection(mc, false);
            mc.world = null;
            mc.player = null;
        }
    }

    /* The logical server's tick, on the server's own thread (the integrated server's; the client's only when the
     * server has none) as FML posts it: ServerTickEvent around MinecraftServer.tick (server_net.c sv_one_tick), and
     * WorldTickEvent around each WorldServer's tick (sv_tick_world), inside which the world's players tick
     * (EntityPlayerMP.onUpdate's PlayerTickEvent and LivingUpdateEvent). A mod that checks it is on the server's
     * thread (MinecraftServer.isCallingFromMinecraftThread: Valkyrien Skies' ship manager) finds it is. */
    private static void serverTick(TickEvent.Phase phase) {
        Host.setLogicalServer(true);
        if (phase == TickEvent.Phase.START) {
            net.minecraft.server.MinecraftServer s = Peers.server();
            if (s != null) s.sc_refresh();
        }
        post(new TickEvent.ServerTickEvent(phase));
        if (phase == TickEvent.Phase.END) Tiles.flushVanilla();
    }

    private static void worldTick(TickEvent.Phase phase, World sw) {
        Host.setLogicalServer(true);
        if (phase == TickEvent.Phase.START) {
            sw.sc_refreshPlayers();
            post(new TickEvent.WorldTickEvent(Side.SERVER, phase, sw));
            return;
        }
        int dim = sw.provider == null ? 0 : sw.provider.getDimension();
        int[] players = Engine.serverPlayers();
        if (players != null) for (int i = 0; i + 1 < players.length; i += 2) {
            if (players[i + 1] != dim) continue;
            EntityPlayer p = Peers.player(sw, players[i]);
            if (p == null) continue;
            Items.tickInventory(p);
            Sim.tickUse(p);
            post(new TickEvent.PlayerTickEvent(TickEvent.Phase.START, p));
            // LivingUpdateEvent: what vanilla's EntityLivingBase.onUpdate posts for every living thing, a player
            // included (Twilight Forest's shields tick in it)
            try { net.minecraftforge.common.ForgeHooks.onLivingUpdate(p); }
            catch (Throwable t) { Host.log(1, "forge: LivingUpdateEvent of a player: " + t); }
            post(new TickEvent.PlayerTickEvent(TickEvent.Phase.END, p));
            p.inventory.sc_flush();
            p.sc_push();
        }
        post(new TickEvent.WorldTickEvent(Side.SERVER, phase, sw));
    }


    /* ------------------------------------------------------------------ helpers */

    static IBlockState stateOf(int legacy) {
        IBlockState s = net.minecraft.block.Block.getStateById((legacy >> 4) | ((legacy & 15) << 12));
        return s != null ? s : net.minecraft.init.Blocks.AIR.getDefaultState();
    }

    static EntityPlayer playerNamed(String name) {
        int[] p = name == null ? null : Engine.playerByName(name);
        return p == null ? null : Peers.player(Peers.world(p[1], false), p[0]);
    }
}
