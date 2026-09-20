/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.properties;

import java.util.*;
import com.google.common.base.Optional;
import com.google.common.collect.ImmutableSet;

public class PropertyInteger extends PropertyHelper<Integer> {
    private final ImmutableSet<Integer> allowedValues;
    protected PropertyInteger(String name, int min, int max) {
        super(name, Integer.class);
        if (min < 0) throw new IllegalArgumentException("Min value of " + name + " must be 0 or greater");
        if (max <= min) throw new IllegalArgumentException("Max value of " + name + " must be greater than min (" + min + ")");
        Set<Integer> s = new LinkedHashSet<>();
        for (int i = min; i <= max; ++i) s.add(i);
        allowedValues = ImmutableSet.copyOf(s);
    }
    public Collection<Integer> getAllowedValues() { return allowedValues; }
    public boolean equals(Object o) { return this == o || (o instanceof PropertyInteger && super.equals(o) && allowedValues.equals(((PropertyInteger) o).allowedValues)); }
    public int hashCode() { return 31 * super.hashCode() + allowedValues.hashCode(); }
    public static PropertyInteger create(String name, int min, int max) { return new PropertyInteger(name, min, max); }
    public Optional<Integer> parseValue(String v) {
        try { Integer i = Integer.valueOf(v); return allowedValues.contains(i) ? Optional.of(i) : Optional.absent(); }
        catch (NumberFormatException e) { return Optional.absent(); }
    }
    public String getName(Integer v) { return v.toString(); }
}
