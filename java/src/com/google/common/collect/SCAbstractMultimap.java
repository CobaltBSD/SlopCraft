/* Guava-compatible multimap base, written from scratch for SlopCraft (not a Guava class name). */
package com.google.common.collect;

import java.util.*;

abstract class SCAbstractMultimap<K, V> implements Multimap<K, V>, java.io.Serializable {
    final Map<K, Collection<V>> map = new LinkedHashMap<>();
    abstract Collection<V> newCollection();
    public int size() { int n = 0; for (Collection<V> c : map.values()) n += c.size(); return n; }
    public boolean isEmpty() { return size() == 0; }
    public boolean containsKey(Object k) { Collection<V> c = map.get(k); return c != null && !c.isEmpty(); }
    public boolean containsValue(Object v) { for (Collection<V> c : map.values()) if (c.contains(v)) return true; return false; }
    public boolean containsEntry(Object k, Object v) { Collection<V> c = map.get(k); return c != null && c.contains(v); }
    public boolean put(K k, V v) { return map.computeIfAbsent(k, x -> newCollection()).add(v); }
    public boolean remove(Object k, Object v) { Collection<V> c = map.get(k); boolean r = c != null && c.remove(v); if (c != null && c.isEmpty()) map.remove(k); return r; }
    public boolean putAll(K k, Iterable<? extends V> vs) { boolean r = false; for (V v : vs) r |= put(k, v); return r; }
    public boolean putAll(Multimap<? extends K, ? extends V> m) { boolean r = false; for (Map.Entry<? extends K, ? extends V> e : m.entries()) r |= put(e.getKey(), e.getValue()); return r; }
    public Collection<V> removeAll(Object k) { Collection<V> c = map.remove(k); return c == null ? newCollection() : c; }
    public void clear() { map.clear(); }
    public Collection<V> get(K k) { return map.computeIfAbsent(k, x -> newCollection()); }
    public Set<K> keySet() { return map.keySet(); }
    public Collection<V> values() { List<V> l = new ArrayList<>(); for (Collection<V> c : map.values()) l.addAll(c); return l; }
    public Collection<Map.Entry<K, V>> entries() { List<Map.Entry<K, V>> l = new ArrayList<>(); for (Map.Entry<K, Collection<V>> e : map.entrySet()) for (V v : e.getValue()) l.add(new AbstractMap.SimpleEntry<>(e.getKey(), v)); return l; }
    public Map<K, Collection<V>> asMap() { return map; }
    public boolean equals(Object o) { return o instanceof Multimap && asMap().equals(((Multimap<?, ?>) o).asMap()); }
    public int hashCode() { return map.hashCode(); }
    public String toString() { return map.toString(); }
}
