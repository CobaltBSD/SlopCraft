/* Guava 21 API subset, written from scratch for SlopCraft (insertion ordered). */
package com.google.common.collect;

import java.util.*;

public abstract class ImmutableMap<K, V> implements Map<K, V>, java.io.Serializable {
    ImmutableMap() {}
    static final class Impl<K, V> extends ImmutableMap<K, V> {
        final LinkedHashMap<K, V> m;
        Impl(LinkedHashMap<K, V> m) { this.m = m; }
        public int size() { return m.size(); }
        public V get(Object k) { return m.get(k); }
        public boolean containsKey(Object k) { return m.containsKey(k); }
        public boolean containsValue(Object v) { return m.containsValue(v); }
        public ImmutableSet<Entry<K, V>> entrySet() {
            LinkedHashSet<Entry<K, V>> s = new LinkedHashSet<>();
            for (Entry<K, V> e : m.entrySet()) s.add(new AbstractMap.SimpleImmutableEntry<>(e.getKey(), e.getValue()));
            return ImmutableSet.copyOf(s);
        }
        public ImmutableSet<K> keySet() { return ImmutableSet.copyOf(m.keySet()); }
        public ImmutableCollection<V> values() { return ImmutableList.copyOf(m.values()); }
    }
    public static <K, V> ImmutableMap<K, V> of() { return new Impl<>(new LinkedHashMap<>()); }
    public static <K, V> ImmutableMap<K, V> of(K k1, V v1) { return build(k1, v1); }
    public static <K, V> ImmutableMap<K, V> of(K k1, V v1, K k2, V v2) { return build(k1, v1, k2, v2); }
    public static <K, V> ImmutableMap<K, V> of(K k1, V v1, K k2, V v2, K k3, V v3) { return build(k1, v1, k2, v2, k3, v3); }
    public static <K, V> ImmutableMap<K, V> of(K k1, V v1, K k2, V v2, K k3, V v3, K k4, V v4) { return build(k1, v1, k2, v2, k3, v3, k4, v4); }
    public static <K, V> ImmutableMap<K, V> of(K k1, V v1, K k2, V v2, K k3, V v3, K k4, V v4, K k5, V v5) { return build(k1, v1, k2, v2, k3, v3, k4, v4, k5, v5); }
    @SuppressWarnings("unchecked") private static <K, V> ImmutableMap<K, V> build(Object... kv) {
        LinkedHashMap<K, V> m = new LinkedHashMap<>();
        for (int i = 0; i < kv.length; i += 2) {
            if (m.put((K) Objects.requireNonNull(kv[i]), (V) Objects.requireNonNull(kv[i + 1])) != null) throw new IllegalArgumentException("duplicate key " + kv[i]);
        }
        return new Impl<>(m);
    }
    @SuppressWarnings("unchecked") public static <K, V> ImmutableMap<K, V> copyOf(Map<? extends K, ? extends V> map) {
        if (map instanceof ImmutableMap) return (ImmutableMap<K, V>) map;
        return new Impl<>(new LinkedHashMap<K, V>(map));
    }
    public static <K, V> Builder<K, V> builder() { return new Builder<>(); }
    public boolean isEmpty() { return size() == 0; }
    public final V put(K k, V v) { throw new UnsupportedOperationException(); }
    public final V remove(Object k) { throw new UnsupportedOperationException(); }
    public final void putAll(Map<? extends K, ? extends V> m) { throw new UnsupportedOperationException(); }
    public final void clear() { throw new UnsupportedOperationException(); }
    public abstract ImmutableSet<Entry<K, V>> entrySet();
    public abstract ImmutableSet<K> keySet();
    public abstract ImmutableCollection<V> values();
    public V getOrDefault(Object k, V d) { V v = get(k); return v != null ? v : d; }
    public boolean equals(Object o) { return o == this || (o instanceof Map && entrySet().equals(((Map<?, ?>) o).entrySet())); }
    public int hashCode() { return entrySet().hashCode(); }
    public String toString() {
        StringBuilder b = new StringBuilder("{");
        boolean first = true;
        for (Entry<K, V> e : entrySet()) { if (!first) b.append(", "); first = false; b.append(e.getKey()).append('=').append(e.getValue()); }
        return b.append('}').toString();
    }
    public static class Builder<K, V> {
        private final LinkedHashMap<K, V> m = new LinkedHashMap<>();
        public Builder() {}
        public Builder<K, V> put(K k, V v) { m.put(Objects.requireNonNull(k), Objects.requireNonNull(v)); return this; }
        public Builder<K, V> put(Entry<? extends K, ? extends V> e) { return put(e.getKey(), e.getValue()); }
        public Builder<K, V> putAll(Map<? extends K, ? extends V> map) { for (Entry<? extends K, ? extends V> e : map.entrySet()) put(e.getKey(), e.getValue()); return this; }
        public ImmutableMap<K, V> build() { return new Impl<>(new LinkedHashMap<>(m)); }
    }
}
