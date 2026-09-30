/* net.minecraft.world.DimensionType, with Forge's register(). Vanilla's three are constants of the enum as they
 * are in vanilla; a mod's (DimensionType.register) cannot be a new constant of a compiled enum without the
 * reflection Forge's EnumHelper uses, which Java 9 and later refuse on a static final field. So a mod's type is a
 * real instance of this enum, made the way the JVM makes an enum constant (Unsafe.allocateInstance) and given its
 * name and ordinal, and kept in a list getById and byName consult as well as values(). A mod holds it, compares
 * it with ==, calls its methods: all as in Forge. Only values() does not list it. */
package net.minecraft.world;

import java.util.ArrayList;
import java.util.List;

public enum DimensionType {
    OVERWORLD(0, "overworld", "", WorldProviderSurface.class),
    NETHER(-1, "the_nether", "_nether", WorldProviderHell.class),
    THE_END(1, "the_end", "_end", WorldProviderEnd.class);

    private int id;
    private String name;
    private String suffix;
    private Class<? extends WorldProvider> clazz;
    private boolean shouldLoadSpawn;

    DimensionType(int idIn, String nameIn, String suffixIn, Class<? extends WorldProvider> clazzIn) {
        this.id = idIn;
        this.name = nameIn;
        this.suffix = suffixIn;
        this.clazz = clazzIn;
        this.shouldLoadSpawn = idIn == 0;
    }

    private static final List<DimensionType> ADDED = new ArrayList<>();

    public int getId() { return id; }
    public String getName() { return name; }
    public String getSuffix() { return suffix; }
    public boolean shouldLoadSpawn() { return shouldLoadSpawn; }
    public DimensionType setLoadSpawn(boolean value) { this.shouldLoadSpawn = value; return this; }

    public WorldProvider createDimension() {
        try {
            return clazz.getConstructor().newInstance();
        } catch (ReflectiveOperationException e) {
            throw new Error("Could not create new dimension", e);
        }
    }

    public static DimensionType getById(int id) {
        for (DimensionType t : values()) if (t.id == id) return t;
        for (DimensionType t : ADDED) if (t.id == id) return t;
        throw new IllegalArgumentException("Invalid dimension id " + id);
    }

    public static DimensionType byName(String nameIn) {
        for (DimensionType t : values()) if (t.name.equals(nameIn)) return t;
        for (DimensionType t : ADDED) if (t.name.equals(nameIn)) return t;
        throw new IllegalArgumentException("Invalid dimension " + nameIn);
    }

    public static DimensionType register(String name, String suffix, int id, Class<? extends WorldProvider> provider, boolean keepLoaded) {
        try {
            java.lang.reflect.Field uf = Class.forName("sun.misc.Unsafe").getDeclaredField("theUnsafe");
            uf.setAccessible(true);
            Object unsafe = uf.get(null);
            DimensionType t = (DimensionType) unsafe.getClass().getMethod("allocateInstance", Class.class).invoke(unsafe, DimensionType.class);
            t.id = id;
            t.name = name;
            t.suffix = suffix;
            t.clazz = provider;
            t.shouldLoadSpawn = keepLoaded;
            java.lang.reflect.Field en = Enum.class.getDeclaredField("name");
            java.lang.reflect.Field eo = Enum.class.getDeclaredField("ordinal");
            en.setAccessible(true);
            eo.setAccessible(true);
            en.set(t, name.toUpperCase(java.util.Locale.ROOT));
            eo.set(t, values().length + ADDED.size());
            ADDED.add(t);
            return t;
        } catch (ReflectiveOperationException | RuntimeException e) {
            throw new IllegalStateException("could not register dimension type " + name, e);
        }
    }
}
