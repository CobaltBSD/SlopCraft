/* net.minecraftforge.fml.common.ObfuscationReflectionHelper, for the build against the real libraries. Forge's
 * maps an SRG name to the running name through FMLDeobfuscatingRemapper, which needs ASM and FML's class loader;
 * here the game runs under SRG names already, so the name a mod passes is the name to look for, and the rest is
 * Forge's own ReflectionHelper (the real one, from net.minecraftforge.fml.relauncher). The whole of Forge's API
 * for the class, with its behaviour. */
package net.minecraftforge.fml.common;

import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.Arrays;

import net.minecraftforge.fml.relauncher.ReflectionHelper;
import net.minecraftforge.fml.relauncher.ReflectionHelper.UnableToAccessFieldException;
import net.minecraftforge.fml.relauncher.ReflectionHelper.UnableToFindFieldException;

public class ObfuscationReflectionHelper {
    @Deprecated
    public static <T, E> T getPrivateValue(Class<? super E> classToAccess, E instance, int fieldIndex) {
        return ReflectionHelper.getPrivateValue(classToAccess, instance, fieldIndex);
    }

    @Deprecated
    public static String[] remapFieldNames(String className, String... fieldNames) { return fieldNames.clone(); }

    @Deprecated
    public static <T, E> T getPrivateValue(Class<? super E> classToAccess, E instance, String... fieldNames) {
        try {
            return ReflectionHelper.getPrivateValue(classToAccess, instance, fieldNames);
        } catch (UnableToFindFieldException | UnableToAccessFieldException e) {
            FMLLog.log.error("Unable to reach any field {} on type {}", Arrays.toString(fieldNames), classToAccess.getName(), e);
            throw e;
        }
    }

    @SuppressWarnings("unchecked")
    public static <T, E> T getPrivateValue(Class<? super E> classToAccess, E instance, String srgName) {
        try {
            return (T) findField(classToAccess, srgName).get(instance);
        } catch (IllegalAccessException e) {
            throw new UnableToAccessFieldException(new String[] {srgName}, e);
        }
    }

    @Deprecated
    public static <T, E> void setPrivateValue(Class<? super T> classToAccess, T instance, E value, int fieldIndex) {
        ReflectionHelper.setPrivateValue(classToAccess, instance, value, fieldIndex);
    }

    @Deprecated
    public static <T, E> void setPrivateValue(Class<? super T> classToAccess, T instance, E value, String... fieldNames) {
        ReflectionHelper.setPrivateValue(classToAccess, instance, value, fieldNames);
    }

    public static <T, E> void setPrivateValue(Class<? super T> classToAccess, T instance, E value, String srgName) {
        try {
            slopcraft.forge.Reflect.setField(findField(classToAccess, srgName), instance, value);
        } catch (Exception e) {
            throw new UnableToAccessFieldException(new String[] {srgName}, e);
        }
    }

    public static Field findField(Class<?> clazz, String srgName) { return ReflectionHelper.findField(clazz, srgName); }

    public static Method findMethod(Class<?> clazz, String srgName, Class<?> returnType, Class<?>... parameterTypes) {
        return ReflectionHelper.findMethod(clazz, srgName, null, parameterTypes);
    }

    public static <T> Constructor<T> findConstructor(Class<T> klass, Class<?>... parameterTypes) {
        return ReflectionHelper.findConstructor(klass, parameterTypes);
    }
}
