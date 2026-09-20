/* Forge 1.12.2 API, written from scratch for SlopCraft. The shim's net.minecraft members carry their SRG names, so
 * the SRG name a mod passes is the real member name. */
package net.minecraftforge.fml.common;

import java.lang.reflect.*;

public class ObfuscationReflectionHelper {
    public static Field findField(Class<?> clazz, String fieldName) {
        for (Class<?> c = clazz; c != null; c = c.getSuperclass()) {
            try { Field f = c.getDeclaredField(fieldName); f.setAccessible(true); return f; } catch (NoSuchFieldException ignored) {}
        }
        throw new ReflectionHelper.UnableToFindFieldException(new String[]{fieldName}, new NoSuchFieldException(fieldName));
    }
    public static Method findMethod(Class<?> clazz, String methodName, Class<?> returnType, Class<?>... params) {
        for (Class<?> c = clazz; c != null; c = c.getSuperclass()) {
            try { Method m = c.getDeclaredMethod(methodName, params); m.setAccessible(true); return m; } catch (NoSuchMethodException ignored) {}
        }
        throw new ReflectionHelper.UnableToFindMethodException(new NoSuchMethodException(methodName));
    }
    @SuppressWarnings("unchecked") public static <T, E> T getPrivateValue(Class<? super E> cls, E instance, String... names) {
        for (String n : names) {
            try { return (T) findField(cls, n).get(instance); } catch (Exception ignored) {}
        }
        throw new ReflectionHelper.UnableToAccessFieldException(names, new NoSuchFieldException(String.join(",", names)));
    }
    public static <T, E> T getPrivateValue(Class<? super E> cls, E instance, int index) { return ReflectionHelper.getPrivateValue(cls, instance, index); }
    public static <T, E> void setPrivateValue(Class<? super T> cls, T instance, E value, String... names) {
        for (String n : names) {
            try { slopcraft.forge.Reflect.setField(findField(cls, n), instance, value); return; } catch (Exception ignored) {}
        }
        throw new ReflectionHelper.UnableToAccessFieldException(names, new NoSuchFieldException(String.join(",", names)));
    }
    public static <T, E> void setPrivateValue(Class<? super T> cls, T instance, E value, int index) { ReflectionHelper.setPrivateValue(cls, instance, value, index); }
    public static String remapFieldNames(String className, String... names) { return names[0]; }
}
