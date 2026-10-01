/* Reflect - field writes that ignore final (Forge's EnumHelper.setFailsafeFieldValue / ObjectHolderRef).
 *
 * The Field.modifiers trick is gone on JDK 12 and newer and sun.misc.Unsafe is not in the Java 8 API this is
 * compiled against, so Unsafe is reached reflectively: it still exists on every JDK 8-25 (jdk.unsupported), and
 * when it does not, setField simply refuses to write final fields instead of failing to load. */
package slopcraft.forge;

import java.lang.reflect.*;

public final class Reflect {
    private static final Object U;                 /* sun.misc.Unsafe, or null */
    private static final Method STATIC_BASE, STATIC_OFF, OBJECT_OFF;
    private static final Method PUT_OBJECT, PUT_INT, PUT_BOOLEAN, PUT_FLOAT, PUT_DOUBLE, PUT_LONG, PUT_SHORT, PUT_BYTE, PUT_CHAR;

    private static Method m(Class<?> c, String name, Class<?>... p) {
        try { return c.getMethod(name, p); } catch (Throwable t) { return null; }
    }

    static {
        Object u = null;
        Class<?> c = null;
        try {
            c = Class.forName("sun.misc.Unsafe");
            Field f = c.getDeclaredField("theUnsafe");
            f.setAccessible(true);
            u = f.get(null);
        } catch (Throwable t) {
            Host.log(1, "forge: sun.misc.Unsafe is unavailable (" + t + "); final fields cannot be injected");
            c = null;
        }
        U = u;
        STATIC_BASE = c == null ? null : m(c, "staticFieldBase", Field.class);
        STATIC_OFF  = c == null ? null : m(c, "staticFieldOffset", Field.class);
        OBJECT_OFF  = c == null ? null : m(c, "objectFieldOffset", Field.class);
        PUT_OBJECT  = c == null ? null : m(c, "putObjectVolatile", Object.class, long.class, Object.class);
        PUT_INT     = c == null ? null : m(c, "putIntVolatile", Object.class, long.class, int.class);
        PUT_BOOLEAN = c == null ? null : m(c, "putBooleanVolatile", Object.class, long.class, boolean.class);
        PUT_FLOAT   = c == null ? null : m(c, "putFloatVolatile", Object.class, long.class, float.class);
        PUT_DOUBLE  = c == null ? null : m(c, "putDoubleVolatile", Object.class, long.class, double.class);
        PUT_LONG    = c == null ? null : m(c, "putLongVolatile", Object.class, long.class, long.class);
        PUT_SHORT   = c == null ? null : m(c, "putShortVolatile", Object.class, long.class, short.class);
        PUT_BYTE    = c == null ? null : m(c, "putByteVolatile", Object.class, long.class, byte.class);
        PUT_CHAR    = c == null ? null : m(c, "putCharVolatile", Object.class, long.class, char.class);
    }

    /** an instance made without running any constructor (Unsafe.allocateInstance), for the engine's view objects */
    @SuppressWarnings("unchecked")
    public static <T> T allocate(Class<T> cls) {
        try {
            return (T) U.getClass().getMethod("allocateInstance", Class.class).invoke(U, cls);
        } catch (Throwable t) {
            throw new IllegalStateException("cannot make a " + cls.getName(), t);
        }
    }

    private static Object call(Method m, Object... args) throws IllegalAccessException {
        if (m == null) throw new IllegalAccessException("sun.misc.Unsafe is unavailable");
        try {
            return m.invoke(U, args);
        } catch (InvocationTargetException e) {
            throw new IllegalAccessException(String.valueOf(e.getCause()));
        }
    }

    public static void setField(Field f, Object target, Object value) throws IllegalAccessException {
        boolean isStatic = Modifier.isStatic(f.getModifiers());
        if (!Modifier.isFinal(f.getModifiers())) { f.setAccessible(true); f.set(target, value); return; }
        if (U == null) throw new IllegalAccessException("cannot write final field " + f);
        Object base = isStatic ? call(STATIC_BASE, f) : target;
        long off = ((Number) call(isStatic ? STATIC_OFF : OBJECT_OFF, f)).longValue();
        Class<?> t = f.getType();
        if (!t.isPrimitive()) call(PUT_OBJECT, base, off, value);
        else if (t == int.class) call(PUT_INT, base, off, value);
        else if (t == boolean.class) call(PUT_BOOLEAN, base, off, value);
        else if (t == float.class) call(PUT_FLOAT, base, off, value);
        else if (t == double.class) call(PUT_DOUBLE, base, off, value);
        else if (t == long.class) call(PUT_LONG, base, off, value);
        else if (t == short.class) call(PUT_SHORT, base, off, value);
        else if (t == byte.class) call(PUT_BYTE, base, off, value);
        else if (t == char.class) call(PUT_CHAR, base, off, value);
    }

    /* the class a static initialiser must have run for before its static finals can be overwritten */
    /** The zero value of a type: what a reflective call passes for a parameter it has nothing better for. */
    public static Object zero(Class<?> t) {
        if (!t.isPrimitive()) return null;
        if (t == boolean.class) return Boolean.FALSE;
        if (t == char.class) return (char) 0;
        if (t == byte.class) return (byte) 0;
        if (t == short.class) return (short) 0;
        if (t == int.class) return 0;
        if (t == long.class) return 0L;
        if (t == float.class) return 0.0F;
        return 0.0D;
    }

    /** A Lookup with private access to cls: MethodHandles.privateLookupIn on Java 9 and newer (reached reflectively,
     *  as the Java 8 API this is compiled against has no such method), Lookup's own (Class, int) constructor with
     *  every access mode on Java 8, where nothing is encapsulated and that constructor is what privateLookupIn's
     *  result amounts to. */
    public static java.lang.invoke.MethodHandles.Lookup privateLookup(Class<?> cls) throws Exception {
        java.lang.invoke.MethodHandles.Lookup own = java.lang.invoke.MethodHandles.lookup();
        Method in;
        try {
            in = java.lang.invoke.MethodHandles.class.getMethod("privateLookupIn", Class.class, java.lang.invoke.MethodHandles.Lookup.class);
        } catch (NoSuchMethodException java8) {
            Constructor<java.lang.invoke.MethodHandles.Lookup> c =
                java.lang.invoke.MethodHandles.Lookup.class.getDeclaredConstructor(Class.class, int.class);
            c.setAccessible(true);
            int all = java.lang.invoke.MethodHandles.Lookup.PUBLIC | java.lang.invoke.MethodHandles.Lookup.PRIVATE
                    | java.lang.invoke.MethodHandles.Lookup.PROTECTED | java.lang.invoke.MethodHandles.Lookup.PACKAGE;
            return c.newInstance(cls, all);
        }
        return (java.lang.invoke.MethodHandles.Lookup) in.invoke(null, cls, own);
    }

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
