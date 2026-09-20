/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public class HashBasedTable<R, C, V> implements Table<R, C, V> {
    private final Map<R, Map<C, V>> m = new LinkedHashMap<>();
    public static <R, C, V> HashBasedTable<R, C, V> create() { return new HashBasedTable<>(); }
    public V get(Object r, Object c) { Map<C, V> row = m.get(r); return row == null ? null : row.get(c); }
    public V put(R r, C c, V v) { return m.computeIfAbsent(r, x -> new LinkedHashMap<>()).put(c, v); }
    public boolean contains(Object r, Object c) { Map<C, V> row = m.get(r); return row != null && row.containsKey(c); }
    public Map<C, V> row(R r) { return m.computeIfAbsent(r, x -> new LinkedHashMap<>()); }
    public Map<R, Map<C, V>> rowMap() { return m; }
    public int size() { int n = 0; for (Map<C, V> row : m.values()) n += row.size(); return n; }
    public void clear() { m.clear(); }
}
