/* Reflect - field writes that ignore final (Forge's EnumHelper.setFailsafeFieldValue / ObjectHolderRef) through
 * sun.misc.Unsafe, which still works on JDK 9-17 where the Field.modifiers trick is gone. */
package slopcraft.forge;

import java.lang.reflect.*;

public final class Reflect {
    private static final sun.misc.Unsafe U;
    static {
        sun.misc.Unsafe u = null;
        try {
            Field f = sun.misc.Unsafe.class.getDeclaredField("theUnsafe");
            f.setAccessible(true);
            u = (sun.misc.Unsafe) f.get(null);
        } catch (Exception e) { Host.logThrowable(e); }
        U = u;
    }

    @SuppressWarnings("deprecation")
    public static void setField(Field f, Object target, Object value) throws IllegalAccessException {
        boolean isStatic = Modifier.isStatic(f.getModifiers());
        if (!Modifier.isFinal(f.getModifiers())) { f.setAccessible(true); f.set(target, value); return; }
        if (U == null) throw new IllegalAccessException("cannot write final field " + f);
        Object base = isStatic ? U.staticFieldBase(f) : target;
        long off = isStatic ? U.staticFieldOffset(f) : U.objectFieldOffset(f);
        Class<?> t = f.getType();
        if (!t.isPrimitive()) U.putObjectVolatile(base, off, value);
        else if (t == int.class) U.putIntVolatile(base, off, (Integer) value);
        else if (t == boolean.class) U.putBooleanVolatile(base, off, (Boolean) value);
        else if (t == float.class) U.putFloatVolatile(base, off, (Float) value);
        else if (t == double.class) U.putDoubleVolatile(base, off, (Double) value);
        else if (t == long.class) U.putLongVolatile(base, off, (Long) value);
        else if (t == short.class) U.putShortVolatile(base, off, (Short) value);
        else if (t == byte.class) U.putByteVolatile(base, off, (Byte) value);
        else if (t == char.class) U.putCharVolatile(base, off, (Character) value);
    }

    /* the class a static initialiser must have run for before its static finals can be overwritten */
    public static void ensureInitialized(Class<?> c) {
        try { Class.forName(c.getName(), true, c.getClassLoader()); } catch (Throwable ignored) {}
    }

    /* true if cls (or a superclass below stop) declares a method name(params) - "does the mod override this?" */
    public static boolean overrides(Class<?> cls, Class<?> stop, String name, Class<?>... params) {
        for (Class<?> c = cls; c != null && c != stop; c = c.getSuperclass()) {
            try { c.getDeclaredMethod(name, params); return true; } catch (NoSuchMethodException ignored) {} catch (NoClassDefFoundError ignored) { return false; }
        }
        return false;
    }
}
