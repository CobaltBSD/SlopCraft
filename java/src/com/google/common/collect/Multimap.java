/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public interface Multimap<K, V> {
    int size();
    boolean isEmpty();
    boolean containsKey(Object k);
    boolean containsValue(Object v);
    boolean containsEntry(Object k, Object v);
    boolean put(K k, V v);
    boolean remove(Object k, Object v);
    boolean putAll(K k, Iterable<? extends V> vs);
    boolean putAll(Multimap<? extends K, ? extends V> m);
    Collection<V> removeAll(Object k);
    void clear();
    Collection<V> get(K k);
    Set<K> keySet();
    Collection<V> values();
    Collection<Map.Entry<K, V>> entries();
    Map<K, Collection<V>> asMap();
}
