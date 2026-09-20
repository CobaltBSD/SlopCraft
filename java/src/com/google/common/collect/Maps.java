/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class Maps {
    private Maps() {}
    public static <K, V> HashMap<K, V> newHashMap() { return new HashMap<>(); }
    public static <K, V> HashMap<K, V> newHashMap(Map<? extends K, ? extends V> m) { return new HashMap<>(m); }
    public static <K, V> HashMap<K, V> newHashMapWithExpectedSize(int n) { return new HashMap<>(Math.max(16, n * 4 / 3 + 1)); }
    public static <K, V> LinkedHashMap<K, V> newLinkedHashMap() { return new LinkedHashMap<>(); }
    public static <K, V> LinkedHashMap<K, V> newLinkedHashMap(Map<? extends K, ? extends V> m) { return new LinkedHashMap<>(m); }
    public static <K extends Comparable, V> TreeMap<K, V> newTreeMap() { return new TreeMap<>(); }
    public static <C, K extends C, V> TreeMap<K, V> newTreeMap(Comparator<C> c) { return new TreeMap<>(c); }
    public static <K extends Enum<K>, V> EnumMap<K, V> newEnumMap(Class<K> c) { return new EnumMap<>(c); }
    public static <K, V> IdentityHashMap<K, V> newIdentityHashMap() { return new IdentityHashMap<>(); }
    public static <K, V> java.util.concurrent.ConcurrentHashMap<K, V> newConcurrentMap() { return new java.util.concurrent.ConcurrentHashMap<>(); }
    public static <K, V> Map.Entry<K, V> immutableEntry(K k, V v) { return new AbstractMap.SimpleImmutableEntry<>(k, v); }
    public static <K, V> ImmutableMap<K, V> uniqueIndex(Iterable<V> values, com.google.common.base.Function<? super V, K> f) {
        ImmutableMap.Builder<K, V> b = ImmutableMap.builder();
        for (V v : values) b.put(f.apply(v), v);
        return b.build();
    }
}
