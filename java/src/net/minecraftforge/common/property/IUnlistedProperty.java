/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.common.property;

public interface IUnlistedProperty<V> {
    String getName();
    boolean isValid(V value);
    Class<V> getType();
    String valueToString(V value);
}
