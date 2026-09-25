/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.common;

import net.minecraftforge.fml.common.eventhandler.EventBus;

public class MinecraftForge {
    /** Every Forge event that is not world generation: the bus mods register on. */
    public static final EventBus EVENT_BUS = new EventBus("MinecraftForge");
    public static final EventBus TERRAIN_GEN_BUS = new EventBus("TERRAIN_GEN_BUS");
    public static final EventBus ORE_GEN_BUS = new EventBus("ORE_GEN_BUS");

    private MinecraftForge() {}
}
