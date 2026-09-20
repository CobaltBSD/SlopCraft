/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.eventhandler;

public interface IContextSetter {
    default void setModContainer(net.minecraftforge.fml.common.ModContainer mod) {}
}
