/* commons-lang3 API subset, written from scratch for SlopCraft. */
package org.apache.commons.lang3;

public class Validate {
    public static <T> T notNull(T o) { if (o == null) throw new NullPointerException("The validated object is null"); return o; }
    public static <T> T notNull(T o, String msg, Object... v) { if (o == null) throw new NullPointerException(String.format(msg, v)); return o; }
    public static void isTrue(boolean b) { if (!b) throw new IllegalArgumentException("The validated expression is false"); }
    public static void isTrue(boolean b, String msg, Object... v) { if (!b) throw new IllegalArgumentException(String.format(msg, v)); }
    public static void isTrue(boolean b, String msg, long v) { if (!b) throw new IllegalArgumentException(String.format(msg, v)); }
    public static void isTrue(boolean b, String msg, double v) { if (!b) throw new IllegalArgumentException(String.format(msg, v)); }
    public static <T extends CharSequence> T notEmpty(T s) { if (s == null || s.length() == 0) throw new IllegalArgumentException("The validated character sequence is empty"); return s; }
    public static <T extends CharSequence> T notBlank(T s) { if (s == null || s.toString().trim().isEmpty()) throw new IllegalArgumentException("The validated character sequence is blank"); return s; }
    public static void validState(boolean b, String msg, Object... v) { if (!b) throw new IllegalStateException(String.format(msg, v)); }
    public static void inclusiveBetween(long lo, long hi, long v) { if (v < lo || v > hi) throw new IllegalArgumentException("The value " + v + " is not in the specified inclusive range of " + lo + " to " + hi); }
}
