/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import java.io.File;
import java.util.Properties;
import net.minecraftforge.fml.common.LoaderState;
import net.minecraftforge.fml.common.ModMetadata;
import org.apache.logging.log4j.LogManager;
import org.apache.logging.log4j.Logger;

public class FMLPreInitializationEvent extends FMLStateEvent {
    public FMLPreInitializationEvent(Object... data) {}
    public LoaderState.ModState getModState() { return LoaderState.ModState.PREINITIALIZED; }
    public File getSourceFile() { return sc_container().getSource(); }
    public File getModConfigurationDirectory() { return slopcraft.forge.Host.configDir(); }
    public File getSuggestedConfigurationFile() { return new File(slopcraft.forge.Host.configDir(), sc_container().getModId() + ".cfg"); }
    public ModMetadata getModMetadata() { return sc_container().getMetadata(); }
    public Logger getModLog() { return LogManager.getLogger(sc_container().getModId()); }
    public Properties getVersionProperties() { return new Properties(); }
    public net.minecraftforge.fml.common.discovery.ASMDataTable getAsmData() { return slopcraft.forge.ModLoader.asmData; }
}
