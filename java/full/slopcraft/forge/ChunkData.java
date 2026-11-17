/* ChunkData - Forge's ChunkDataEvent and a chunk's capabilities, over the engine's chunk saving (src/world.c
 * g_mods_chunk_data_hook, src/forge/forge_fml.inc).
 *
 * Forge's AnvilChunkLoader hands its handlers the chunk's whole compound: ChunkDataEvent.Load once the chunk's
 * entities and tile entities are in (ChunkIOProvider.syncCallback), before ChunkEvent.Load, and ChunkDataEvent.Save
 * after writeChunkToNBT, before the compound is written - so what a Save handler adds is in the file, and its Load
 * handler reads it back. The engine's chunk saving is C; it keeps the compound it read until the chunk's entities are
 * in, and the one it is about to write, and gives them to Java here while a handler listens.
 *
 * A Chunk is a view of the engine's chunk (World.getChunk), and the world keeps one per loaded chunk (World.sc_chunk),
 * so a handler's chunk is the same object every time - a map keyed by it, or its capabilities, last as long as the
 * chunk is loaded, as Forge's Chunk does. Its capabilities are gathered when the view is made (Forge's Chunk
 * constructor: ForgeEventFactory.gatherCapabilities, AttachCapabilitiesEvent<Chunk>), read from the compound's
 * Level.ForgeCaps as it loads and written there as it saves, as AnvilChunkLoader does. */
package slopcraft.forge;

import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.world.World;
import net.minecraft.world.chunk.Chunk;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.AttachCapabilitiesEvent;
import net.minecraftforge.event.world.ChunkDataEvent;
import net.minecraftforge.fml.common.eventhandler.EventBus;

public final class ChunkData {
    private ChunkData() {}

    /** what forge_fml.inc asks for: a handler listens for ChunkDataEvent.Load (1) or .Save (2), a mod may attach
     *  capabilities to a chunk (4), a world keeps views of its chunks (8: their unloads are wanted) */
    public static final int LOAD = 1, SAVE = 2, CAPS = 4, VIEWS = 8;

    private static int generation = -1, listened;
    /** a view was kept (World.sc_chunk): every chunk unload is then wanted, so it can be let go */
    static volatile boolean viewsKept;

    /** forge_fml.inc, before each chunk load, save and unload */
    public static synchronized int mask() {
        int g = EventBus.sc_generation;
        if (g != generation) {
            generation = g;
            int m = 0;
            try {
                if (MinecraftForge.EVENT_BUS.hasListeners(ChunkDataEvent.Load.class)) m |= LOAD;
                if (MinecraftForge.EVENT_BUS.hasListeners(ChunkDataEvent.Save.class)) m |= SAVE;
                if (MinecraftForge.EVENT_BUS.hasListeners(AttachCapabilitiesEvent.class)) m |= CAPS;
            } catch (Throwable t) {
                Host.log(1, "forge: the listeners of ChunkDataEvent: " + t);
            }
            listened = m;
        }
        return listened | (viewsKept ? VIEWS : 0);
    }

    /** World.sc_chunk kept a view: the engine tells this layer of every chunk unload from now on */
    public static void kept() { viewsKept = true; }

    /** World.getChunk: whether a new view should gather capabilities */
    public static boolean capsWanted() { return (mask() & CAPS) != 0; }

    /** forge_fml.inc: the chunk at (cx, cz) was read from disk. data is its whole compound when a Load handler
     *  listens, else only {Level: {ForgeCaps}} for the view's capabilities. */
    public static void load(int dim, int cx, int cz, byte[] data) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            Chunk c = w.sc_chunk(cx, cz, true, true);
            NBTTagCompound root = data == null ? new NBTTagCompound() : Tiles.nbt(data);
            NBTTagCompound level = root.getCompoundTag("Level");
            // AnvilChunkLoader.readChunkFromNBT: the capabilities come back before the entities and the event
            if (c != null && c.getCapabilities() != null && level.hasKey("ForgeCaps")) {
                try { c.getCapabilities().deserializeNBT(level.getCompoundTag("ForgeCaps")); }
                catch (Throwable t) { Host.log(1, "forge: a chunk capability failed to read its state: " + t); }
            }
            if (c != null && (mask() & LOAD) != 0) Events.post(new ChunkDataEvent.Load(c, root));
        } catch (Throwable t) {
            Host.log(1, "forge: ChunkDataEvent.Load failed: " + t);
            Host.logThrowable(t);
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** forge_fml.inc: the chunk at (cx, cz) is being written. data is its whole compound when a Save handler listens
     *  (the compound to write comes back, as the handlers left it), else null (only {ForgeCaps} comes back, or null
     *  when the chunk has no capabilities). */
    public static byte[] save(int dim, int cx, int cz, byte[] data) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            Chunk c = w.sc_chunk(cx, cz, data != null, true);
            NBTTagCompound caps = null;
            // AnvilChunkLoader.writeChunkToNBT: Level.ForgeCaps, when the chunk has capabilities
            if (c != null && c.getCapabilities() != null) {
                try { caps = c.getCapabilities().serializeNBT(); }
                catch (Throwable t) {
                    Host.log(1, "forge: A capability provider has thrown an exception trying to write state. It will not persist. "
                                + "Report this to the mod author: " + t);
                }
            }
            if (data == null) {
                if (caps == null) return null;
                NBTTagCompound r = new NBTTagCompound();
                r.setTag("ForgeCaps", caps);
                return Tiles.bytes(r);
            }
            NBTTagCompound root = Tiles.nbt(data);
            if (caps != null) {
                // one CapabilityDispatcher per chunk in Forge, so one ForgeCaps: the entries already there (the Lua
                // mods' chunk capabilities, written before this) stay beside the Java providers' own
                NBTTagCompound level = root.getCompoundTag("Level");
                NBTTagCompound all = level.getCompoundTag("ForgeCaps");
                for (String k : caps.getKeySet()) all.setTag(k, caps.getTag(k));
                level.setTag("ForgeCaps", all);
            }
            if (c != null) Events.post(new ChunkDataEvent.Save(c, root));
            return Tiles.bytes(root);
        } catch (Throwable t) {
            Host.log(1, "forge: ChunkDataEvent.Save failed: " + t);
            Host.logThrowable(t);
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** forge_fml.inc: the chunk at (cx, cz) of the world is no longer loaded - its view goes */
    public static void unload(int dim, boolean remote, int cx, int cz) {
        World w = Peers.existing(dim, remote);
        if (w != null) w.sc_dropChunk(cx, cz);
    }
}
