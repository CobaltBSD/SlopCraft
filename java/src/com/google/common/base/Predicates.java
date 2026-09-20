/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class Predicates {
    private Predicates() {}
    public static <T> Predicate<T> alwaysTrue() { return t -> true; }
    public static <T> Predicate<T> alwaysFalse() { return t -> false; }
    public static <T> Predicate<T> notNull() { return t -> t != null; }
    public static <T> Predicate<T> isNull() { return t -> t == null; }
    public static <T> Predicate<T> not(Predicate<T> p) { return t -> !p.apply(t); }
    public static <T> Predicate<T> and(Predicate<? super T> a, Predicate<? super T> b) { return t -> a.apply(t) && b.apply(t); }
    public static <T> Predicate<T> or(Predicate<? super T> a, Predicate<? super T> b) { return t -> a.apply(t) || b.apply(t); }
    public static <T> Predicate<T> equalTo(T v) { return t -> java.util.Objects.equals(t, v); }
    public static Predicate<Object> instanceOf(Class<?> c) { return c::isInstance; }
    public static <T> Predicate<T> in(java.util.Collection<? extends T> c) { return c::contains; }
}
