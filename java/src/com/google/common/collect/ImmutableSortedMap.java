/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class ImmutableSortedMap<K, V> extends ImmutableMap<K, V> implements SortedMap<K, V> {
    private final TreeMap<K, V> m;
    private ImmutableSortedMap(TreeMap<K, V> m) { this.m = m; }
    public static <K extends Comparable<? super K>, V> ImmutableSortedMap<K, V> copyOf(Map<? extends K, ? extends V> map) { return new ImmutableSortedMap<>(new TreeMap<K, V>(map)); }
    public static <K extends Comparable<? super K>, V> ImmutableSortedMap<K, V> of() { return new ImmutableSortedMap<>(new TreeMap<K, V>()); }
    public int size() { return m.size(); }
    public V get(Object k) { return m.get(k); }
    public boolean containsKey(Object k) { return m.containsKey(k); }
    public boolean containsValue(Object v) { return m.containsValue(v); }
    public ImmutableSet<Entry<K, V>> entrySet() { return ImmutableSet.copyOf(m.entrySet()); }
    public ImmutableSet<K> keySet() { return ImmutableSet.copyOf(m.keySet()); }
    public ImmutableCollection<V> values() { return ImmutableList.copyOf(m.values()); }
    public Comparator<? super K> comparator() { return m.comparator(); }
    public SortedMap<K, V> subMap(K a, K b) { return Collections.unmodifiableSortedMap(m.subMap(a, b)); }
    public SortedMap<K, V> headMap(K a) { return Collections.unmodifiableSortedMap(m.headMap(a)); }
    public SortedMap<K, V> tailMap(K a) { return Collections.unmodifiableSortedMap(m.tailMap(a)); }
    public K firstKey() { return m.firstKey(); }
    public K lastKey() { return m.lastKey(); }
}
