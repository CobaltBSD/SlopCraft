/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

public interface SetMultimap<K, V> extends Multimap<K, V> {
    java.util.Set<V> get(K k);
}
