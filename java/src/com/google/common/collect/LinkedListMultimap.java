/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class LinkedListMultimap<K, V> extends SCAbstractMultimap<K, V> implements ListMultimap<K, V> {
    private LinkedListMultimap() {}
    public static <K, V> LinkedListMultimap<K, V> create() { return new LinkedListMultimap<>(); }
    Collection<V> newCollection() { return new ArrayList<>(); }
    public List<V> get(K k) { return (List<V>) super.get(k); }
}
