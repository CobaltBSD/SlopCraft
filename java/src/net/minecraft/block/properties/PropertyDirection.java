/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.block.properties;

import java.util.*;
import com.google.common.base.Predicate;
import com.google.common.base.Predicates;
import net.minecraft.util.EnumFacing;

public class PropertyDirection extends PropertyEnum<EnumFacing> {
    protected PropertyDirection(String name, Collection<EnumFacing> values) { super(name, EnumFacing.class, values); }
    public static PropertyDirection create(String name) { return create(name, Predicates.<EnumFacing>alwaysTrue()); }
    public static PropertyDirection create(String name, Predicate<EnumFacing> filter) {
        List<EnumFacing> l = new ArrayList<>();
        for (EnumFacing f : EnumFacing.values()) if (filter.apply(f)) l.add(f);
        return create(name, l);
    }
    public static PropertyDirection create(String name, Collection<EnumFacing> values) { return new PropertyDirection(name, values); }
}
