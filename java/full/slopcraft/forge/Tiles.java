/* Tiles - a Forge mod's tile entities, as the engine's ModTileProvider (src/mods_tiles.c, src/forge/forge_ext.c).
 *
 * The TileEntity objects are the mod's own classes running their own code (TileEntity is real bytecode here); this
 * keeps them per World view and position, as a Chunk's tile entity map does. The engine says when one comes to be
 * (load: its block was placed - the object comes from Block.createTileEntity - or its chunk was read, and the
 * object is TileEntity.create's), when one goes away (unload), and asks for its record (save: writeToNBT, updateTag:
 * getUpdateTag). The ITickable ones are ticked once per tick of their world, after the engine's own tile entities,
 * as World.updateEntities ticks them. A client world's tile entities get the server's tags through clientData
 * (handleUpdateTag for chunk data, onDataPacket for SPacketUpdateTileEntity). */
package slopcraft.forge;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.nbt.CompressedStreamTools;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.network.play.server.SPacketUpdateTileEntity;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.util.ITickable;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.World;

public final class Tiles {
    private Tiles() {}

    static volatile boolean wired;

    static native void nBlock(int blockId, int metas);
    static native void nId(String id);
    static native void nMarkDirty(int dim, boolean remote, int x, int z);
    static native boolean nSendUpdate(int dim, int x, int y, int z, int action, byte[] nbt);

    /** the tile entities of one world view, by position (BlockPos.toLong) */
    public static final class Of {
        final Map<Long, TileEntity> byPos = new HashMap<>();
        final List<TileEntity> tickable = new ArrayList<>();
    }

    private static final Map<World, Of> WORLDS = new HashMap<>();

    public static synchronized Of of(World w) { return WORLDS.computeIfAbsent(w, k -> new Of()); }

    /* ------------------------------------------------------------------ registration (Registrar, GameRegistry) */

    /** the metadata values of a block whose states carry a tile entity (Block.hasTileEntity), given to the engine */
    static void block(Block b, int engineId) {
        if (!wired) return;
        int mask = 0;
        for (int m = 0; m < 16; m++) {
            try {
                @SuppressWarnings("deprecation") IBlockState s = b.getStateFromMeta(m);
                if (s != null && b.hasTileEntity(s)) mask |= 1 << m;
            } catch (Throwable ignored) { /* a meta the block does not map */ }
        }
        if (mask != 0) nBlock(engineId, mask);
    }

    /** a tile entity id (TileEntity.register / GameRegistry.registerTileEntity): records with it are ours */
    public static void id(String id) {
        if (wired && id != null) nId(id);
    }

    /* ------------------------------------------------------------------ vanilla's tile entities
     * A chest or a mob spawner is the engine's: its record is C's. A mod that asks the server's World for one
     * (Twilight Forest's structures: a chest's loot table, a spawner's mob; IndustrialCraft's machines: the chest
     * beside them to put their output in) gets vanilla's TileEntity made from the record. Its items are the record's,
     * live: the NonNullList a vanilla container keeps them in is replaced by one that reads and writes the engine's
     * slots (LiveSlots), so its IInventory methods and its IItemHandler capability (InvWrapper, SidedInvWrapper,
     * VanillaDoubleChestItemHandler over both halves, VanillaHopperItemHandler) move items the engine's hoppers,
     * comparators and windows see at once, and see theirs. Whatever else its code changes (a loot table, a spawner's
     * mob, a furnace's cook time, a hopper's cooldown) is written back into the record (flushVanilla) - only what the
     * mod changed, so the engine's own ticking of the same record in between is kept - after the generator's
     * populate, and at the end of the server's tick. Until then the same object is handed out for the position. */
    private static final class Held {
        final TileEntity te;
        final NBTTagCompound base;      // what the object wrote when it was made: null for a block a mod just placed
        final LiveSlots live;           // its items, when it is a container
        Held(TileEntity te, NBTTagCompound base, LiveSlots live) { this.te = te; this.base = base; this.live = live; }
    }
    private static final Map<World, Map<Long, Held>> VANILLA = new HashMap<>();

    public static synchronized TileEntity vanilla(World w, BlockPos pos) {
        if (w == null || w.isRemote || !wired) return null;
        Map<Long, Held> m = VANILLA.computeIfAbsent(w, k -> new HashMap<>());
        Held h = m.get(pos.toLong());
        if (h != null) return h.te;
        IBlockState s = w.getBlockState(pos);
        Block b = s.getBlock();
        if (b.getRegistryName() == null || !"minecraft".equals(b.getRegistryName().getNamespace()) || !b.hasTileEntity(s)) return null;
        TileEntity te = null;
        try {
            BlockPos at = pos.toImmutable();
            byte[] rec = Engine.nVanillaTile(w.sc_dim, pos.getX(), pos.getY(), pos.getZ());
            boolean record = rec != null && rec.length > 0;
            if (record && nbt(rec).hasKey("LootTable")) {
                // TileEntityLockableLoot.fillWithLoot(null), the engine's, as any access to the inventory rolls it
                Engine.nContainerFillLoot(w.sc_dim, pos.getX(), pos.getY(), pos.getZ());
                rec = Engine.nVanillaTile(w.sc_dim, pos.getX(), pos.getY(), pos.getZ());
            }
            // a block the mod's code just placed has a new tile entity, as vanilla's chunk makes one (not the record
            // the engine made for it, which already says what a default one saves: a spawner's pig)
            Set<Long> placed = PLACED.get(w);
            boolean fresh = placed != null && placed.contains(pos.toLong());
            if (record && !fresh) te = TileEntity.create(w, nbt(rec));
            if (te == null) te = b.createTileEntity(w, s);
            if (te == null) return null;
            te.setWorld(w);
            te.setPos(at);
            // live slots need the engine's record to be there: a chunk still being generated has none yet, and its
            // chest keeps its items in the object until the write-back puts the record where the generator's go
            LiveSlots live = record ? LiveSlots.install(te, w, at) : null;
            NBTTagCompound base = null;
            if (!fresh) {
                base = te.writeToNBT(new NBTTagCompound());
                if (live != null) base.removeTag("Items");
            }
            m.put(pos.toLong(), new Held(te, base, live));
            return te;
        } catch (Throwable t) {
            Host.log(1, "forge: the tile entity of " + b.getRegistryName() + " at " + pos + ": " + t);
            return null;
        }
    }

    /** what the mod's code did to a vanilla tile entity, into the engine's record: the stacks it changed in place,
     *  and every key of writeToNBT it changed (all of them for a block it placed itself) - not its live items, and
     *  not what only the engine changed since */
    private static void writeBack(World w, Held h) {
        TileEntity te = h.te;
        if (te.isInvalid()) return;
        BlockPos p = te.getPos();
        try {
            // r4: a readFromNBT of the mod's put a list of its own where the live one stood: its items are a key the
            // mod's code changed like any other, and go into the record whole
            boolean live = h.live != null && h.live.installedIn(te);
            if (live) h.live.sync();
            NBTTagCompound mine = te.writeToNBT(new NBTTagCompound());
            if (live) mine.removeTag("Items");
            byte[] cur = Engine.nVanillaTile(w.sc_dim, p.getX(), p.getY(), p.getZ());
            NBTTagCompound out;
            boolean changed = false;
            if (cur == null || cur.length == 0) {
                out = mine;                                     // no record yet (a chunk being generated): all of it
                changed = true;
            } else {
                out = nbt(cur);
                net.minecraft.util.ResourceLocation key = TileEntity.getKey(te.getClass());
                if (key == null || !key.equals(new net.minecraft.util.ResourceLocation(out.getString("id")))) return;   // another block now
                for (String k : mine.getKeySet()) {
                    net.minecraft.nbt.NBTBase v = mine.getTag(k);
                    if (h.base != null && v.equals(h.base.getTag(k))) continue;          // not the mod's change
                    if (v.equals(out.getTag(k))) continue;
                    out.setTag(k, v.copy());
                    changed = true;
                }
                if (h.base != null) for (String k : h.base.getKeySet()) {
                    if (mine.hasKey(k) || !out.hasKey(k)) continue;                    // a key the mod's code dropped
                    out.removeTag(k);
                    changed = true;
                }
            }
            if (!changed) return;
            if (TRACE) Host.log(0, "tiles: vanilla " + te.getClass().getSimpleName() + " at " + p + " written back: " + out);
            Engine.nVanillaTileSet(w.sc_dim, p.getX(), p.getY(), p.getZ(), bytes(out));
        } catch (Throwable t) {
            Host.log(1, "forge: saving the tile entity at " + p + ": " + t);
        }
    }

    /** the vanilla tile entities handed out: their state back into the engine's records */
    public static synchronized void flushVanilla() {
        PLACED.clear();
        if (VANILLA.isEmpty()) return;
        for (Map.Entry<World, Map<Long, Held>> e : VANILLA.entrySet())
            for (Held h : e.getValue().values()) writeBack(e.getKey(), h);
        VANILLA.clear();
    }

    private static final Map<World, Set<Long>> PLACED = new HashMap<>();

    /** the block at pos is about to change: a vanilla tile entity handed out for it is written back and let go, and
     *  the next one asked for there is a new one */
    public static synchronized void forgetVanilla(World w, BlockPos pos) {
        PLACED.computeIfAbsent(w, k -> new HashSet<>()).add(pos.toLong());
        Map<Long, Held> m = VANILLA.get(w);
        Held h = m == null ? null : m.remove(pos.toLong());
        if (h != null) writeBack(w, h);
    }

    /** TileEntity.markDirty on a vanilla container handed out: the stacks the mod changed in place go in now */
    private static synchronized void vanillaDirty(World w, BlockPos pos) {
        Map<Long, Held> m = VANILLA.get(w);
        Held h = m == null ? null : m.get(pos.toLong());
        if (h != null && h.live != null && h.live.installedIn(h.te)) h.live.sync();
    }

    /** A vanilla container's items as the engine's record has them, slot by slot (forge_ext.c n_container_slot /
     *  n_container_set_slot). A stack read is handed out as the same object until the engine's slot changes, so a
     *  mod that changes it in place (getStackInSlot(i).shrink(1), as IInventory allows) is seen: sync writes such a
     *  change back, on markDirty and at the end of the tick, unless the engine changed the slot meanwhile. */
    static final class LiveSlots extends java.util.AbstractList<net.minecraft.item.ItemStack> {
        final int dim, x, y, z, size;
        final net.minecraft.item.ItemStack[] cache, snap;
        final byte[][] seen;
        /** r4: the field the list stands in and the list itself, to tell whether the mod's code replaced it */
        java.lang.reflect.Field field;
        Object list;

        /** whether the container still keeps its items in this list: a readFromNBT of the mod's (Template.
         *  addBlocksToWorld, a mod's own copy of a chest) puts a NonNullList of its own there */
        boolean installedIn(TileEntity te) {
            try { return field != null && field.get(te) == list; }
            catch (IllegalAccessException e) { return false; }
        }

        LiveSlots(World w, BlockPos p, int size) {
            this.dim = w.sc_dim; this.x = p.getX(); this.y = p.getY(); this.z = p.getZ(); this.size = size;
            cache = new net.minecraft.item.ItemStack[size];
            snap = new net.minecraft.item.ItemStack[size];
            seen = new byte[size][];
        }

        /** the container's NonNullList (TileEntityChest.chestContents, TileEntityFurnace.furnaceItemStacks, ...)
         *  replaced by one over the engine's slots; null for a tile entity that keeps no such list */
        static LiveSlots install(TileEntity te, World w, BlockPos p) throws IllegalAccessException {
            if (!(te instanceof net.minecraft.inventory.IInventory)) return null;
            for (Class<?> c = te.getClass(); c != null && c != TileEntity.class; c = c.getSuperclass()) {
                for (java.lang.reflect.Field f : c.getDeclaredFields()) {
                    if (java.lang.reflect.Modifier.isStatic(f.getModifiers()) || f.getType() != net.minecraft.util.NonNullList.class) continue;
                    f.setAccessible(true);
                    Object was = f.get(te);
                    if (!(was instanceof net.minecraft.util.NonNullList)) continue;
                    LiveSlots s = new LiveSlots(w, p, ((net.minecraft.util.NonNullList<?>) was).size());
                    LiveList l = new LiveList(s);
                    f.set(te, l);
                    s.field = f;
                    s.list = l;
                    return s;
                }
            }
            return null;
        }

        private byte[] read(int i) {
            byte[] b = Engine.nContainerSlot(dim, x, y, z, i);
            return b == null ? new byte[0] : b;
        }

        @Override public int size() { return size; }

        @Override public net.minecraft.item.ItemStack get(int i) {
            if (i < 0 || i >= size) throw new IndexOutOfBoundsException("slot " + i + " of " + size);
            byte[] now = read(i);
            if (cache[i] != null && java.util.Arrays.equals(now, seen[i])) return cache[i];
            net.minecraft.item.ItemStack s = now.length == 0 ? net.minecraft.item.ItemStack.EMPTY : Bridge.stackFromNbt(now);
            cache[i] = s;
            snap[i] = s.copy();
            seen[i] = now;
            return s;
        }

        @Override public net.minecraft.item.ItemStack set(int i, net.minecraft.item.ItemStack s) {
            net.minecraft.item.ItemStack old = get(i);
            if (s == null) s = net.minecraft.item.ItemStack.EMPTY;
            Engine.nContainerSetSlot(dim, x, y, z, i, Bridge.stackToNbt(s));
            cache[i] = s;
            snap[i] = s.copy();
            seen[i] = read(i);
            return old;
        }

        void sync() {
            for (int i = 0; i < size; i++) {
                net.minecraft.item.ItemStack s = cache[i];
                if (s == null || net.minecraft.item.ItemStack.areItemStacksEqual(s, snap[i])) continue;
                if (!java.util.Arrays.equals(read(i), seen[i])) continue;     // the engine's change since stands
                Engine.nContainerSetSlot(dim, x, y, z, i, Bridge.stackToNbt(s));
                snap[i] = s.copy();
                seen[i] = read(i);
            }
        }
    }

    /** NonNullList's constructor is protected: this is the list LiveSlots stands behind */
    static final class LiveList extends net.minecraft.util.NonNullList<net.minecraft.item.ItemStack> {
        LiveList(LiveSlots s) { super(s, net.minecraft.item.ItemStack.EMPTY); }
    }

    /* ------------------------------------------------------------------ the world's side (World view methods) */

    public static synchronized TileEntity get(World w, BlockPos pos) {
        return of(w).byPos.get(pos.toLong());
    }

    public static synchronized void put(World w, BlockPos pos, TileEntity te) {
        Of o = of(w);
        TileEntity old = o.byPos.put(pos.toLong(), te);
        if (old != null && old != te) {
            o.tickable.remove(old);
            old.invalidate();
        }
        te.setWorld(w);
        te.setPos(pos);
        te.validate();
        if (te instanceof ITickable && !o.tickable.contains(te)) o.tickable.add(te);
        w.loadedTileEntityList.add(te);
        if (te instanceof ITickable) w.tickableTileEntities.add(te);
    }

    public static synchronized TileEntity remove(World w, BlockPos pos) {
        Of o = of(w);
        TileEntity te = o.byPos.remove(pos.toLong());
        if (te != null) {
            o.tickable.remove(te);
            w.loadedTileEntityList.remove(te);
            w.tickableTileEntities.remove(te);
        }
        return te;
    }

    public static void markDirty(World w, BlockPos pos) {
        if (!wired) return;
        nMarkDirty(w.sc_dim, w.isRemote, pos.getX(), pos.getZ());
        if (!w.isRemote) vanillaDirty(w, pos);
    }

    /** World.notifyBlockUpdate on the server: the tile entity's update packet to the clients watching it */
    public static void sendUpdate(World w, BlockPos pos) {
        if (!wired || w.isRemote) return;
        TileEntity te = get(w, pos);
        if (te == null) return;
        SPacketUpdateTileEntity p;
        try { p = te.getUpdatePacket(); } catch (Throwable t) { Host.log(1, "forge: " + te.getClass().getName() + ".getUpdatePacket failed: " + t); return; }
        if (p == null || p.getNbtCompound() == null) return;
        nSendUpdate(w.sc_dim, pos.getX(), pos.getY(), pos.getZ(), p.getTileEntityType(), bytes(p.getNbtCompound()));
    }

    /* ------------------------------------------------------------------ the engine's side (forge_ext.c) */

    private static final Set<String> FAILED = new HashSet<>();
    private static final boolean TRACE = Boolean.getBoolean("slopcraft.forge.traceTiles");

    private static void trace(String what, World w, int x, int y, int z, TileEntity te) {
        if (TRACE) Host.log(0, "tiles: " + what + " " + (w.isRemote ? "client" : "server") + " dim " + w.sc_dim + " at " + x + "," + y + "," + z
                               + (te == null ? "" : " " + te.getClass().getName()));
    }

    private static void failed(TileEntity te, String what, Throwable t) {
        String key = (te == null ? "?" : te.getClass().getName()) + "." + what;
        synchronized (FAILED) {
            if (!FAILED.add(key)) return;
        }
        Host.log(1, "forge: " + key + " failed: " + t);
        Host.logThrowable(t);
    }

    /* ---- the engine's calls, each on the logical side of the world it names (getEffectiveSide): a tile entity
     * made here asks it in its constructor, as IndustrialCraft's do, and runs as a server one or a client one after */

    static void load(int dim, boolean remote, int x, int y, int z, byte[] tag) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try { load0(dim, remote, x, y, z, tag); }
        finally { Host.setLogicalServer(saved); }
    }

    /** a command rewrote the record (/setblock with a tag, /blockdata, /clone): TileEntity.readFromNBT, as vanilla's
     *  commands do it on the live object, and its update to the clients */
    static void read(int dim, boolean remote, int x, int y, int z, byte[] tag) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            World w = Peers.world(dim, remote);
            BlockPos pos = new BlockPos(x, y, z);
            TileEntity te = get(w, pos);
            if (te == null) {
                // made from the command's tag (/setblock ... {SkullType:3b}): the clients watching it are sent it, as
                // vanilla's PlayerChunkMapEntry sends a changed block's tile entity
                load0(dim, remote, x, y, z, tag);
                if (!remote) sendUpdate(w, pos);
                return;
            }
            try {
                te.readFromNBT(nbt(tag));
                te.markDirty();
                IBlockState state = w.getBlockState(pos);
                w.notifyBlockUpdate(pos, state, state, 3);
            } catch (Throwable t) { failed(te, "readFromNBT", t); }
            trace("read", w, x, y, z, te);
        } finally { Host.setLogicalServer(saved); }
    }

    static void unload(int dim, boolean remote, int x, int y, int z, boolean removed) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try { unload0(dim, remote, x, y, z, removed); }
        finally { Host.setLogicalServer(saved); }
    }

    static byte[] save(int dim, boolean remote, int x, int y, int z) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try { return save0(dim, remote, x, y, z); }
        finally { Host.setLogicalServer(saved); }
    }

    static byte[] updateTag(int dim, boolean remote, int x, int y, int z) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try { return updateTag0(dim, remote, x, y, z); }
        finally { Host.setLogicalServer(saved); }
    }

    static void clientData(int dim, int x, int y, int z, byte[] tag, int action) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        try { clientData0(dim, x, y, z, tag, action); }
        finally { Host.setLogicalServer(saved); }
    }

    static boolean keep(int dim, boolean remote, int x, int y, int z, int oldLegacy, int newLegacy) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try { return keep0(dim, remote, x, y, z, oldLegacy, newLegacy); }
        finally { Host.setLogicalServer(saved); }
    }

    static void tick(int dim, boolean remote) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try { tick0(dim, remote); }
        finally { Host.setLogicalServer(saved); }
    }

    private static void load0(int dim, boolean remote, int x, int y, int z, byte[] tag) {
        if (remote) Events.refreshClient();
        World w = Peers.world(dim, remote);
        BlockPos pos = new BlockPos(x, y, z);
        NBTTagCompound nbt = tag == null ? null : nbt(tag);
        TileEntity te = null;
        IBlockState state = w.getBlockState(pos);
        try {
            if (nbt != null && !remote) te = TileEntity.create(w, nbt);
            if (te == null) {
                te = state.getBlock().createTileEntity(w, state);
                if (te != null && nbt != null) {
                    te.setWorld(w);
                    te.setPos(pos);
                    if (remote) te.handleUpdateTag(nbt);
                    else te.readFromNBT(nbt);
                }
            }
        } catch (Throwable t) {
            failed(te, "load", t);
            return;
        }
        trace(nbt == null ? "new" : "loaded", w, x, y, z, te);
        if (te == null) return;
        put(w, pos, te);
        try { te.onLoad(); } catch (Throwable t) { failed(te, "onLoad", t); }
        if (remote) {
            // the server's data for it came before the block did (a /setblock with a tag sends the tile entity's
            // packet at once, the block change with the next batch): it is the tile entity's now
            Object[] p;
            synchronized (PENDING) { p = PENDING.remove(pendingKey(dim, pos)); }
            if (p != null) applyClientData(te, pos, (NBTTagCompound) p[0], (Integer) p[1]);
        }
    }

    /** the client data that arrived for a position with no tile entity yet, by dim and position */
    private static final Map<String, Object[]> PENDING = new HashMap<>();

    private static String pendingKey(int dim, BlockPos pos) { return dim + ":" + pos.toLong(); }

    private static void applyClientData(TileEntity te, BlockPos pos, NBTTagCompound nbt, int action) {
        try {
            if (action < 0) te.handleUpdateTag(nbt);
            else if (vanillaAction(te, action)) te.readFromNBT(nbt);
            else te.onDataPacket(Net.clientHandler().getNetworkManager(), new SPacketUpdateTileEntity(pos, action, nbt));
        } catch (Throwable t) { failed(te, "onDataPacket", t); }
    }

    private static void unload0(int dim, boolean remote, int x, int y, int z, boolean removed) {
        World w = Peers.world(dim, remote);
        TileEntity te = remove(w, new BlockPos(x, y, z));
        trace(removed ? "removed" : "unloaded", w, x, y, z, te);
        if (te == null) return;
        try {
            if (removed) te.invalidate();
            else te.onChunkUnload();
        } catch (Throwable t) { failed(te, removed ? "invalidate" : "onChunkUnload", t); }
    }

    private static byte[] save0(int dim, boolean remote, int x, int y, int z) {
        TileEntity te = get(Peers.world(dim, remote), new BlockPos(x, y, z));
        if (te == null) return null;
        trace("saved", te.getWorld(), x, y, z, te);
        try { return bytes(te.writeToNBT(new NBTTagCompound())); }
        catch (Throwable t) { failed(te, "writeToNBT", t); return null; }
    }

    private static byte[] updateTag0(int dim, boolean remote, int x, int y, int z) {
        TileEntity te = get(Peers.world(dim, remote), new BlockPos(x, y, z));
        if (te == null) return null;
        try { return bytes(te.getUpdateTag()); }
        catch (Throwable t) { failed(te, "getUpdateTag", t); return null; }
    }

    private static void clientData0(int dim, int x, int y, int z, byte[] tag, int action) {
        Events.refreshClient();
        World w = Peers.world(dim, true);
        BlockPos pos = new BlockPos(x, y, z);
        NBTTagCompound nbt = tag == null ? new NBTTagCompound() : nbt(tag);
        TileEntity te = get(w, pos);
        if (te == null) {
            IBlockState state = w.getBlockState(pos);
            try { te = state.getBlock().createTileEntity(w, state); } catch (Throwable t) { failed(null, "createTileEntity", t); }
            if (te == null) {
                // the block is not here yet: kept for the tile entity it will have (load0)
                synchronized (PENDING) {
                    if (PENDING.size() > 256) PENDING.clear();
                    PENDING.put(pendingKey(dim, pos), new Object[] {nbt, action});
                }
                return;
            }
            put(w, pos, te);
            try { te.onLoad(); } catch (Throwable t) { failed(te, "onLoad", t); }
        }
        applyClientData(te, pos, nbt, action);
    }

    /** NetHandlerPlayClient.handleUpdateTileEntity: the packet types vanilla reads into its own tile entity classes
     *  itself (a skull's 4 - Twilight Forest's trophies are TileEntitySkulls), where every other goes to onDataPacket */
    private static boolean vanillaAction(TileEntity te, int action) {
        switch (action) {
            case 1: return te instanceof net.minecraft.tileentity.TileEntityMobSpawner;
            case 2: return te instanceof net.minecraft.tileentity.TileEntityCommandBlock;
            case 3: return te instanceof net.minecraft.tileentity.TileEntityBeacon;
            case 4: return te instanceof net.minecraft.tileentity.TileEntitySkull;
            case 5: return te instanceof net.minecraft.tileentity.TileEntityFlowerPot;
            case 6: return te instanceof net.minecraft.tileentity.TileEntityBanner;
            case 7: return te instanceof net.minecraft.tileentity.TileEntityStructure;
            case 8: return te instanceof net.minecraft.tileentity.TileEntityEndGateway;
            case 9: return te instanceof net.minecraft.tileentity.TileEntitySign;
            case 10: return te instanceof net.minecraft.tileentity.TileEntityShulkerBox;
            case 11: return te instanceof net.minecraft.tileentity.TileEntityBed;
            default: return false;
        }
    }

    private static boolean keep0(int dim, boolean remote, int x, int y, int z, int oldLegacy, int newLegacy) {
        World w = Peers.world(dim, remote);
        BlockPos pos = new BlockPos(x, y, z);
        TileEntity te = get(w, pos);
        if (te == null) return (oldLegacy >> 4) == (newLegacy >> 4);
        IBlockState o = Block.getStateById((oldLegacy >> 4) | ((oldLegacy & 15) << 12));
        IBlockState n = Block.getStateById((newLegacy >> 4) | ((newLegacy & 15) << 12));
        try { return !te.shouldRefresh(w, pos, o, n); }
        catch (Throwable t) { failed(te, "shouldRefresh", t); return (oldLegacy >> 4) == (newLegacy >> 4); }
    }

    /** the tick a world's tickable list was last read for, and its tiles then (by identity) */
    private static final Map<World, Long> TICKABLE_AT = new java.util.WeakHashMap<>();
    private static final Map<World, java.util.Set<TileEntity>> TICKABLE = new java.util.WeakHashMap<>();

    /** World.updateEntities' ITickable.update of the tile at x,y,z, in the engine's order of the world's tickable tile
     *  entities, vanilla's and the mods' together (tile_tick.c): ticked when it is on the world's tickableTileEntities
     *  as the tick started (read once a tick), valid and in its world */
    static void tickOne(int dim, boolean remote, int x, int y, int z) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            World w = Peers.world(dim, remote);
            if (w == null) return;
            long now = w.getTotalWorldTime();
            java.util.Set<TileEntity> set;
            synchronized (Tiles.class) {
                Long at = TICKABLE_AT.get(w);
                set = TICKABLE.get(w);
                if (at == null || at != now || set == null) {
                    set = java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<>());
                    set.addAll(w.tickableTileEntities);
                    TICKABLE.put(w, set);
                    TICKABLE_AT.put(w, now);
                }
            }
            TileEntity te = get(w, new BlockPos(x, y, z));
            if (!(te instanceof ITickable) || te.isInvalid() || !te.hasWorld() || !set.contains(te)) return;
            try { ((ITickable) te).update(); }
            catch (Throwable t) { failed(te, "update", t); }
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    private static void tick0(int dim, boolean remote) {
        World w = Peers.world(dim, remote);
        // World.updateEntities ticks the world's tickableTileEntities, which a tile entity may leave: IndustrialCraft's
        // take themselves off it in onLoad when they do not run on that side (a charge pad's client copy, which would
        // otherwise run the server's logic with no energy and switch itself off)
        TileEntity[] list;
        synchronized (Tiles.class) { list = w.tickableTileEntities.toArray(new TileEntity[0]); }
        for (TileEntity te : list) {
            if (!(te instanceof ITickable) || te.isInvalid() || !te.hasWorld()) continue;
            try { ((ITickable) te).update(); }
            catch (Throwable t) { failed(te, "update", t); }
        }
    }

    /* ---- the engine's hoppers (tile_tick.c, through forge_ext.c): the tile entity's items on one side, as Forge's
     * VanillaInventoryCodeHooks reaches them - its IItemHandler capability, or a plain (sided) IInventory wrapped as
     * vanilla's hopper would use it. Stacks cross as NBT (Bridge), so a Lua mod's item goes in as its stand-in. */

    private static net.minecraftforge.items.IItemHandler itemHandler(int dim, int x, int y, int z, int side) {
        TileEntity te = get(Peers.world(dim, false), new BlockPos(x, y, z));
        if (te == null || te.isInvalid()) return null;
        net.minecraft.util.EnumFacing f = side >= 0 && side < 6 ? net.minecraft.util.EnumFacing.byIndex(side) : null;
        try {
            net.minecraftforge.common.capabilities.Capability<net.minecraftforge.items.IItemHandler> cap =
                net.minecraftforge.items.CapabilityItemHandler.ITEM_HANDLER_CAPABILITY;
            if (cap != null && te.hasCapability(cap, f)) {
                net.minecraftforge.items.IItemHandler h = te.getCapability(cap, f);
                if (h != null) return h;
            }
            if (te instanceof net.minecraft.inventory.ISidedInventory)
                return new net.minecraftforge.items.wrapper.SidedInvWrapper((net.minecraft.inventory.ISidedInventory) te, f);
            if (te instanceof net.minecraft.inventory.IInventory)
                return new net.minecraftforge.items.wrapper.InvWrapper((net.minecraft.inventory.IInventory) te);
        } catch (Throwable t) { failed(te, "getCapability", t); }
        return null;
    }

    /** how many slots the side has; -1 for no inventory there */
    static int itemSlots(int dim, int x, int y, int z, int side) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            net.minecraftforge.items.IItemHandler h = itemHandler(dim, x, y, z, side);
            return h == null ? -1 : h.getSlots();
        } catch (Throwable t) { failed(null, "getSlots", t); return -1; }
        finally { Host.setLogicalServer(saved); }
    }

    /** ItemHandlerHelper.insertItem over every slot: what is left of the stack (the whole of it when nothing took it) */
    static byte[] itemInsert(int dim, int x, int y, int z, int side, byte[] stack, boolean simulate) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            net.minecraftforge.items.IItemHandler h = itemHandler(dim, x, y, z, side);
            net.minecraft.item.ItemStack s = Bridge.stackFromNbt(stack);
            if (h == null || s.isEmpty()) return stack;       // an item Java cannot hold is not taken, never lost
            return Bridge.stackToNbt(net.minecraftforge.items.ItemHandlerHelper.insertItem(h, s, simulate));
        } catch (Throwable t) { failed(null, "insertItem", t); return stack; }
        finally { Host.setLogicalServer(saved); }
    }

    /** IItemHandler.extractItem */
    static byte[] itemExtract(int dim, int x, int y, int z, int side, int slot, int amount, boolean simulate) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            net.minecraftforge.items.IItemHandler h = itemHandler(dim, x, y, z, side);
            if (h == null || slot < 0 || slot >= h.getSlots()) return new byte[0];
            return Bridge.stackToNbt(h.extractItem(slot, amount, simulate));
        } catch (Throwable t) { failed(null, "extractItem", t); return new byte[0]; }
        finally { Host.setLogicalServer(saved); }
    }

    /** Chunk.getTileEntityMap: the tile entities in one chunk */
    public static synchronized Map<BlockPos, TileEntity> inChunk(World w, int cx, int cz) {
        Map<BlockPos, TileEntity> out = new HashMap<>();
        for (TileEntity te : of(w).byPos.values()) {
            BlockPos p = te.getPos();
            if (p != null && p.getX() >> 4 == cx && p.getZ() >> 4 == cz) out.put(p, te);
        }
        return out;
    }

    static synchronized void worldClosed(int dim, boolean remote) {
        World w = Peers.world(dim, remote);
        Of o = WORLDS.remove(w);
        if (o != null) for (TileEntity te : o.byPos.values()) {
            try { te.onChunkUnload(); } catch (Throwable t) { failed(te, "onChunkUnload", t); }
        }
        w.loadedTileEntityList.clear();
        w.tickableTileEntities.clear();
    }

    /* ------------------------------------------------------------------ NBT across the boundary (forge_jvm.c) */

    static NBTTagCompound nbt(byte[] b) {
        try { return CompressedStreamTools.read(new DataInputStream(new ByteArrayInputStream(b))); }
        catch (IOException | RuntimeException e) { return new NBTTagCompound(); }
    }

    public static byte[] bytes(NBTTagCompound c) {
        try {
            ByteArrayOutputStream bo = new ByteArrayOutputStream();
            CompressedStreamTools.write(c, new DataOutputStream(bo));
            return bo.toByteArray();
        } catch (IOException e) {
            return null;
        }
    }
}
