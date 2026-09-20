/* commons-lang3 API subset, written from scratch for SlopCraft. */
package org.apache.commons.lang3;

public class ArrayUtils {
    public static final int[] EMPTY_INT_ARRAY = new int[0];
    public static final String[] EMPTY_STRING_ARRAY = new String[0];
    public static final Object[] EMPTY_OBJECT_ARRAY = new Object[0];
    public static boolean contains(Object[] a, Object o) { return indexOf(a, o) >= 0; }
    public static boolean contains(int[] a, int v) { if (a != null) for (int x : a) if (x == v) return true; return false; }
    public static int indexOf(Object[] a, Object o) { if (a != null) for (int i = 0; i < a.length; i++) if (java.util.Objects.equals(a[i], o)) return i; return -1; }
    public static boolean isEmpty(Object[] a) { return a == null || a.length == 0; }
    public static boolean isEmpty(int[] a) { return a == null || a.length == 0; }
    public static int[] toPrimitive(Integer[] a) { int[] r = new int[a.length]; for (int i = 0; i < a.length; i++) r[i] = a[i]; return r; }
    public static Integer[] toObject(int[] a) { Integer[] r = new Integer[a.length]; for (int i = 0; i < a.length; i++) r[i] = a[i]; return r; }
    public static int[] add(int[] a, int v) { int[] r = java.util.Arrays.copyOf(a == null ? EMPTY_INT_ARRAY : a, (a == null ? 0 : a.length) + 1); r[r.length - 1] = v; return r; }
    @SuppressWarnings("unchecked") public static <T> T[] add(T[] a, T v) { T[] r = java.util.Arrays.copyOf(a, a.length + 1); r[a.length] = v; return r; }
    @SafeVarargs public static <T> T[] addAll(T[] a, T... b) { T[] r = java.util.Arrays.copyOf(a, a.length + b.length); System.arraycopy(b, 0, r, a.length, b.length); return r; }
}
