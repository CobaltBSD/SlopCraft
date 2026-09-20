/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public abstract class Optional<T> implements java.io.Serializable {
    Optional() {}
    private static final Optional<Object> ABSENT = new Optional<Object>() {
        public boolean isPresent() { return false; }
        public Object get() { throw new IllegalStateException("Optional.get() cannot be called on an absent value"); }
        public Object or(Object d) { return d; }
        public Object orNull() { return null; }
        public String toString() { return "Optional.absent()"; }
    };
    @SuppressWarnings("unchecked") public static <T> Optional<T> absent() { return (Optional<T>) ABSENT; }
    public static <T> Optional<T> of(T v) {
        Preconditions.checkNotNull(v);
        return new Optional<T>() {
            public boolean isPresent() { return true; }
            public T get() { return v; }
            public T or(T d) { return v; }
            public T orNull() { return v; }
            public boolean equals(Object o) { return o instanceof Optional && ((Optional<?>) o).isPresent() && v.equals(((Optional<?>) o).get()); }
            public int hashCode() { return 0x598df91c + v.hashCode(); }
            public String toString() { return "Optional.of(" + v + ")"; }
        };
    }
    public static <T> Optional<T> fromNullable(T v) { return v == null ? Optional.<T>absent() : of(v); }
    public abstract boolean isPresent();
    public abstract T get();
    public abstract T or(T def);
    public abstract T orNull();
    public java.util.Optional<T> toJavaUtil() { return java.util.Optional.ofNullable(orNull()); }
}
