/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class Preconditions {
    private Preconditions() {}
    public static void checkArgument(boolean b) { if (!b) throw new IllegalArgumentException(); }
    public static void checkArgument(boolean b, Object msg) { if (!b) throw new IllegalArgumentException(String.valueOf(msg)); }
    public static void checkArgument(boolean b, String fmt, Object... args) { if (!b) throw new IllegalArgumentException(Strings.lenientFormat(fmt, args)); }
    public static void checkState(boolean b) { if (!b) throw new IllegalStateException(); }
    public static void checkState(boolean b, Object msg) { if (!b) throw new IllegalStateException(String.valueOf(msg)); }
    public static void checkState(boolean b, String fmt, Object... args) { if (!b) throw new IllegalStateException(Strings.lenientFormat(fmt, args)); }
    public static <T> T checkNotNull(T t) { if (t == null) throw new NullPointerException(); return t; }
    public static <T> T checkNotNull(T t, Object msg) { if (t == null) throw new NullPointerException(String.valueOf(msg)); return t; }
    public static <T> T checkNotNull(T t, String fmt, Object... args) { if (t == null) throw new NullPointerException(Strings.lenientFormat(fmt, args)); return t; }
    public static int checkElementIndex(int i, int size) { if (i < 0 || i >= size) throw new IndexOutOfBoundsException("index " + i + " size " + size); return i; }
    public static int checkElementIndex(int i, int size, String desc) { if (i < 0 || i >= size) throw new IndexOutOfBoundsException(desc + " " + i + " size " + size); return i; }
    public static int checkPositionIndex(int i, int size) { if (i < 0 || i > size) throw new IndexOutOfBoundsException("index " + i + " size " + size); return i; }
}
