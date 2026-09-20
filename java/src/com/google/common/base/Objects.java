/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class Objects {
    private Objects() {}
    public static boolean equal(Object a, Object b) { return java.util.Objects.equals(a, b); }
    public static int hashCode(Object... o) { return java.util.Arrays.hashCode(o); }
    public static MoreObjects.ToStringHelper toStringHelper(Object self) { return MoreObjects.toStringHelper(self); }
    public static <T> T firstNonNull(T a, T b) { return MoreObjects.firstNonNull(a, b); }
}
