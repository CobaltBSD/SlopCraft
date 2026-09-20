/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class HashMultimap<K, V> extends SCAbstractMultimap<K, V> implements SetMultimap<K, V> {
    private HashMultimap() {}
    public static <K, V> HashMultimap<K, V> create() { return new HashMultimap<>(); }
    Collection<V> newCollection() { return new LinkedHashSet<>(); }
    public Set<V> get(K k) { return (Set<V>) super.get(k); }
}
