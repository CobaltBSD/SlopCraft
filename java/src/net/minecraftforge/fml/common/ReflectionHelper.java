/* Forge 1.12.2 API (the relauncher.ReflectionHelper implementation), written from scratch for SlopCraft. */
package net.minecraftforge.fml.common;

import java.lang.reflect.*;

public class ReflectionHelper {
    public static class UnableToFindMethodException extends RuntimeException {
        public UnableToFindMethodException(String[] names, Exception e) { super(e); }
        public UnableToFindMethodException(Throwable e) { super(e); }
    }
    public static class UnableToFindClassException extends RuntimeException {
        public UnableToFindClassException(String[] names, Exception e) { super(e); }
    }
    public static class UnableToAccessFieldException extends RuntimeException {
        public UnableToAccessFieldException(String[] names, Exception e) { super(e); }
    }
    public static class UnableToFindFieldException extends RuntimeException {
        public UnableToFindFieldException(String[] names, Exception e) { super(e); }
    }
    public static Field findField(Class<?> clazz, String... names) {
        for (String n : names) {
            for (Class<?> c = clazz; c != null; c = c.getSuperclass()) {
                try { Field f = c.getDeclaredField(n); f.setAccessible(true); return f; } catch (NoSuchFieldException ignored) {}
            }
        }
        throw new UnableToFindFieldException(names, new NoSuchFieldException(String.join(",", names)));
    }
    public static Method findMethod(Class<?> clazz, String name, String obfName, Class<?>... params) {
        for (String n : new String[]{obfName, name}) {
            if (n == null) continue;
            for (Class<?> c = clazz; c != null; c = c.getSuperclass()) {
                try { Method m = c.getDeclaredMethod(n, params); m.setAccessible(true); return m; } catch (NoSuchMethodException ignored) {}
            }
        }
        throw new UnableToFindMethodException(new NoSuchMethodException(name));
    }
    @SuppressWarnings("unchecked") public static <T, E> T getPrivateValue(Class<? super E> cls, E instance, int index) {
        try { Field f = cls.getDeclaredFields()[index]; f.setAccessible(true); return (T) f.get(instance); }
        catch (Exception e) { throw new UnableToAccessFieldException(new String[0], e); }
    }
    @SuppressWarnings("unchecked") public static <T, E> T getPrivateValue(Class<? super E> cls, E instance, String... names) {
        try { return (T) findField(cls, names).get(instance); } catch (Exception e) { throw new UnableToAccessFieldException(names, e); }
    }
    public static <T, E> void setPrivateValue(Class<? super T> cls, T instance, E value, int index) {
        try { slopcraft.forge.Reflect.setField(cls.getDeclaredFields()[index], instance, value); }
        catch (Exception e) { throw new UnableToAccessFieldException(new String[0], e); }
    }
    public static <T, E> void setPrivateValue(Class<? super T> cls, T instance, E value, String... names) {
        try { slopcraft.forge.Reflect.setField(findField(cls, names), instance, value); } catch (Exception e) { throw new UnableToAccessFieldException(names, e); }
    }
    public static Class<? super Object> getClass(ClassLoader loader, String... names) {
        for (String n : names) {
            try { @SuppressWarnings("unchecked") Class<? super Object> c = (Class<? super Object>) Class.forName(n, false, loader); return c; } catch (Exception ignored) {}
        }
        throw new UnableToFindClassException(names, new ClassNotFoundException(String.join(",", names)));
    }
}
