/* Java8Reflect - Class.getDeclaredField as Java 8 answered it, for the mods' classes LoaderCompat points at it: the
 * same field, and for Field.class's "modifiers" or AccessibleObject.class's "override" (which Java 12 and later
 * leave out of getDeclaredField) the field
 * itself, from the JDK's unfiltered list (Class.getDeclaredFields0, reached through java.lang being open to the
 * game: src/forge/forge_jvm.c). */
package slopcraft.forge;

import java.lang.reflect.Field;
import java.lang.reflect.Method;

public final class Java8Reflect {
    private Java8Reflect() {}

    private static Method fields0;

    public static Field getDeclaredField(Class<?> c, String name) throws NoSuchFieldException {
        try {
            return c.getDeclaredField(name);
        } catch (NoSuchFieldException e) {
            // the reflection classes' own fields (Field.modifiers, AccessibleObject.override), which getDeclaredField
            // filters out since Java 12
            if (c.getPackage() == null || !c.getPackage().getName().equals("java.lang.reflect")) throw e;
            try {
                if (fields0 == null) {
                    Method m = Class.class.getDeclaredMethod("getDeclaredFields0", boolean.class);
                    m.setAccessible(true);
                    fields0 = m;
                }
                for (Field f : (Field[]) fields0.invoke(c, false)) if (f.getName().equals(name)) return f;
            } catch (ReflectiveOperationException | RuntimeException x) { /* the JDK keeps it nowhere we can see */ }
            throw e;
        }
    }
}
