/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

public interface BiMap<K, V> extends java.util.Map<K, V> {
    V forcePut(K k, V v);
    BiMap<V, K> inverse();
}
