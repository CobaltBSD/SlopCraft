/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.LoaderState;

public class FMLPostInitializationEvent extends FMLStateEvent {
    public FMLPostInitializationEvent(Object... data) {}
    public LoaderState.ModState getModState() { return LoaderState.ModState.POSTINITIALIZED; }
    /** no soft-dependency proxies: the absent mod's class is never made (FML's answer when the mod is missing) */
    public java.util.Optional<?> buildSoftDependProxy(String modId, String className, Object... arguments) { return java.util.Optional.empty(); }
}
