/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class Iterators {
    private Iterators() {}
    public static int size(Iterator<?> it) { int n = 0; while (it.hasNext()) { it.next(); n++; } return n; }
    @SafeVarargs public static <T> UnmodifiableIterator<T> forArray(T... a) { Iterator<T> it = Arrays.asList(a).iterator(); return new UnmodifiableIterator<T>() { public boolean hasNext() { return it.hasNext(); } public T next() { return it.next(); } }; }
    public static <T> UnmodifiableIterator<T> singletonIterator(T t) { return forArray(t); }
    public static <T> Iterator<T> emptyIterator() { return Collections.emptyIterator(); }
    public static <T> T getNext(Iterator<? extends T> it, T def) { return it.hasNext() ? it.next() : def; }
}
