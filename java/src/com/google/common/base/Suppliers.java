/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class Suppliers {
    private Suppliers() {}
    public static <T> Supplier<T> ofInstance(T t) { return () -> t; }
    public static <T> Supplier<T> memoize(Supplier<T> s) {
        return new Supplier<T>() {
            private boolean done; private T v;
            public synchronized T get() { if (!done) { v = s.get(); done = true; } return v; }
        };
    }
}
