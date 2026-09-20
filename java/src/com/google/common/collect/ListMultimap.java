/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

public interface ListMultimap<K, V> extends Multimap<K, V> {
    java.util.List<V> get(K k);
}
