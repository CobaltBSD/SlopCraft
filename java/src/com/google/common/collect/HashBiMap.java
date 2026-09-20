/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class HashBiMap<K, V> extends AbstractMap<K, V> implements BiMap<K, V> {
    private final Map<K, V> fwd;
    private final Map<V, K> back;
    private HashBiMap<V, K> inv;
    private HashBiMap(Map<K, V> f, Map<V, K> b) { fwd = f; back = b; }
    public static <K, V> HashBiMap<K, V> create() { return new HashBiMap<>(new LinkedHashMap<>(), new LinkedHashMap<>()); }
    public static <K, V> HashBiMap<K, V> create(int n) { return create(); }
    public V put(K k, V v) {
        if (back.containsKey(v) && !Objects.equals(back.get(v), k)) throw new IllegalArgumentException("value already present: " + v);
        return forcePut(k, v);
    }
    public V forcePut(K k, V v) {
        K oldK = back.remove(v);
        if (oldK != null) fwd.remove(oldK);
        V old = fwd.put(k, v);
        if (old != null) back.remove(old);
        back.put(v, k);
        return old;
    }
    public V remove(Object k) { V v = fwd.remove(k); if (v != null) back.remove(v); return v; }
    public V get(Object k) { return fwd.get(k); }
    public boolean containsKey(Object k) { return fwd.containsKey(k); }
    public boolean containsValue(Object v) { return back.containsKey(v); }
    public Set<Entry<K, V>> entrySet() { return Collections.unmodifiableMap(fwd).entrySet(); }
    public BiMap<V, K> inverse() { if (inv == null) { inv = new HashBiMap<>(back, fwd); inv.inv = this; } return inv; }
}
