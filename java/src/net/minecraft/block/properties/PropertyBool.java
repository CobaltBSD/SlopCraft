/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.properties;

import java.util.Collection;
import com.google.common.base.Optional;
import com.google.common.collect.ImmutableSet;

public class PropertyBool extends PropertyHelper<Boolean> {
    private final ImmutableSet<Boolean> allowedValues = ImmutableSet.of(true, false);
    protected PropertyBool(String name) { super(name, Boolean.class); }
    public Collection<Boolean> getAllowedValues() { return allowedValues; }
    public static PropertyBool create(String name) { return new PropertyBool(name); }
    public Optional<Boolean> parseValue(String v) { return !"true".equals(v) && !"false".equals(v) ? Optional.absent() : Optional.of(Boolean.valueOf(v)); }
    public String getName(Boolean v) { return v.toString(); }
    public boolean equals(Object o) { return this == o || (o instanceof PropertyBool && super.equals(o)); }
    public int hashCode() { return 31 * super.hashCode() + allowedValues.hashCode(); }
}
