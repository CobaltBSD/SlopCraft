/* SCSaveHandler - the one part of a SaveHandler a mod's code uses through MapStorage: where a WorldSavedData file
 * lives (<world>/data/<name>.dat, or DIM<n>/data for a dimension's own storage). Everything else about saving is the
 * engine's (level.dat, the chunks, the players), so the rest answers as a handler with nothing to do. */
package slopcraft.forge;

import java.io.File;

import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.world.WorldProvider;
import net.minecraft.world.chunk.storage.IChunkLoader;
import net.minecraft.world.storage.IPlayerFileData;
import net.minecraft.world.storage.ISaveHandler;
import net.minecraft.world.storage.WorldInfo;

public final class SCSaveHandler implements ISaveHandler {
    private final File dir;

    /** dir: the directory holding "data" (null: a client world, which saves nothing) */
    public SCSaveHandler(File dir) { this.dir = dir; }

    public File getWorldDirectory() { return dir; }

    public File getMapFileFromName(String mapName) {
        if (dir == null) return null;
        File data = new File(dir, "data");
        if (!data.isDirectory()) data.mkdirs();
        return new File(data, mapName + ".dat");
    }

    public WorldInfo loadWorldInfo() { return null; }
    public void checkSessionLock() {}
    public IChunkLoader getChunkLoader(WorldProvider provider) { return null; }
    public void saveWorldInfoWithPlayer(WorldInfo worldInformation, NBTTagCompound tagCompound) {}
    public void saveWorldInfo(WorldInfo worldInformation) {}
    public IPlayerFileData getPlayerNBTManager() { return null; }
    public void flush() {}
    /** vanilla's TemplateManager: the world's own structures/ first, then the ones in the jars (a mod's
     *  assets/<mod>/structures, Twilight Forest's courtyard and graveyard pieces) */
    private static net.minecraft.world.gen.structure.template.TemplateManager templates;
    public net.minecraft.world.gen.structure.template.TemplateManager getStructureTemplateManager() {
        synchronized (SCSaveHandler.class) {
            if (templates == null) {
                File base = dir != null ? new File(dir, "structures") : new File(".");
                templates = new SCTemplateManager(base.getPath(),   // r4: the save's registry numbers on disk
                    net.minecraftforge.fml.common.FMLCommonHandler.instance().getDataFixer());
            }
            return templates;
        }
    }
}
