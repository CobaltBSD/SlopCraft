/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class ArrayListMultimap<K, V> extends SCAbstractMultimap<K, V> implements ListMultimap<K, V> {
    private ArrayListMultimap() {}
    public static <K, V> ArrayListMultimap<K, V> create() { return new ArrayListMultimap<>(); }
    Collection<V> newCollection() { return new ArrayList<>(); }
    public List<V> get(K k) { return (List<V>) super.get(k); }
}
