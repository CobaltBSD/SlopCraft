/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class MoreObjects {
    private MoreObjects() {}
    public static <T> T firstNonNull(T a, T b) { if (a != null) return a; if (b != null) return b; throw new NullPointerException(); }
    public static ToStringHelper toStringHelper(Object self) { return new ToStringHelper(self.getClass().getSimpleName()); }
    public static ToStringHelper toStringHelper(Class<?> c) { return new ToStringHelper(c.getSimpleName()); }
    public static ToStringHelper toStringHelper(String name) { return new ToStringHelper(name); }
    public static final class ToStringHelper {
        private final StringBuilder sb;
        private boolean first = true;
        ToStringHelper(String name) { sb = new StringBuilder(name).append('{'); }
        public ToStringHelper add(String k, Object v) { if (!first) sb.append(", "); first = false; sb.append(k).append('=').append(v); return this; }
        public ToStringHelper add(String k, int v) { return add(k, (Object) v); }
        public ToStringHelper add(String k, long v) { return add(k, (Object) v); }
        public ToStringHelper add(String k, boolean v) { return add(k, (Object) v); }
        public ToStringHelper add(String k, double v) { return add(k, (Object) v); }
        public ToStringHelper add(String k, float v) { return add(k, (Object) v); }
        public ToStringHelper addValue(Object v) { if (!first) sb.append(", "); first = false; sb.append(v); return this; }
        public ToStringHelper omitNullValues() { return this; }
        public String toString() { return sb.toString() + "}"; }
    }
}
