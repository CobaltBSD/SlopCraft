/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.properties;

import java.util.Collection;
import com.google.common.base.Optional;

public interface IProperty<T extends Comparable<T>> {
    String getName();
    Collection<T> getAllowedValues();
    Class<T> getValueClass();
    Optional<T> parseValue(String value);
    String getName(T value);
}
