/* Minecraft 1.12.2 API, written from scratch for SlopCraft. sc_* members bind the property to the engine's
 * Property table (value order on the C side). */
package net.minecraft.block.properties;

import com.google.common.base.MoreObjects;

public abstract class PropertyHelper<T extends Comparable<T>> implements IProperty<T> {
    private final Class<T> valueClass;
    private final String name;
    /* engine value names in C order (bound on first registration of a block using the property) */
    public String[] sc_cNames;
    protected PropertyHelper(String name, Class<T> valueClass) { this.valueClass = valueClass; this.name = name; }
    public String getName() { return name; }
    public Class<T> getValueClass() { return valueClass; }
    public String toString() { return MoreObjects.toStringHelper(this).add("name", name).add("clazz", valueClass).add("values", getAllowedValues()).toString(); }
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof PropertyHelper)) return false;
        PropertyHelper<?> p = (PropertyHelper<?>) o;
        return valueClass.equals(p.valueClass) && name.equals(p.name);
    }
    public int hashCode() { return 31 * valueClass.hashCode() + name.hashCode(); }
}
