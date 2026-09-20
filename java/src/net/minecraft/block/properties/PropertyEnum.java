/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.properties;

import java.util.*;
import com.google.common.base.Optional;
import com.google.common.base.Predicate;
import com.google.common.collect.ImmutableSet;
import net.minecraft.util.IStringSerializable;

public class PropertyEnum<T extends Enum<T> & IStringSerializable> extends PropertyHelper<T> {
    private final ImmutableSet<T> allowedValues;
    private final Map<String, T> nameToValue = new HashMap<>();
    protected PropertyEnum(String name, Class<T> cls, Collection<T> values) {
        super(name, cls);
        allowedValues = ImmutableSet.copyOf(values);
        for (T t : values) {
            String n = t.getName();
            if (nameToValue.containsKey(n)) throw new IllegalArgumentException("Multiple values have the same name '" + n + "'");
            nameToValue.put(n, t);
        }
    }
    public Collection<T> getAllowedValues() { return allowedValues; }
    public Optional<T> parseValue(String v) { return Optional.fromNullable(nameToValue.get(v)); }
    public String getName(T v) { return v.getName(); }
    public boolean equals(Object o) { return this == o || (o instanceof PropertyEnum && super.equals(o) && allowedValues.equals(((PropertyEnum<?>) o).allowedValues) && nameToValue.equals(((PropertyEnum<?>) o).nameToValue)); }
    public int hashCode() { return 31 * (31 * super.hashCode() + allowedValues.hashCode()) + nameToValue.hashCode(); }
    public static <T extends Enum<T> & IStringSerializable> PropertyEnum<T> create(String name, Class<T> cls) { return create(name, cls, t -> true); }
    public static <T extends Enum<T> & IStringSerializable> PropertyEnum<T> create(String name, Class<T> cls, Predicate<T> filter) {
        List<T> l = new ArrayList<>();
        for (T t : cls.getEnumConstants()) if (filter.apply(t)) l.add(t);
        return create(name, cls, l);
    }
    @SafeVarargs public static <T extends Enum<T> & IStringSerializable> PropertyEnum<T> create(String name, Class<T> cls, T... values) { return create(name, cls, Arrays.asList(values)); }
    public static <T extends Enum<T> & IStringSerializable> PropertyEnum<T> create(String name, Class<T> cls, Collection<T> values) { return new PropertyEnum<>(name, cls, values); }
}
