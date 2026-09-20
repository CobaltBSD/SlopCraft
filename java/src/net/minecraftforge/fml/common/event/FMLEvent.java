/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.event;

import net.minecraftforge.fml.common.ModContainer;

public class FMLEvent {
    private ModContainer modContainer;
    public final String getEventType() { return getClass().getSimpleName(); }
    public String description() { return getEventType(); }
    public void applyModContainer(ModContainer activeContainer) { modContainer = activeContainer; }
    protected ModContainer sc_container() { return modContainer; }
}
