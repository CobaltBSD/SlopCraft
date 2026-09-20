/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public interface Table<R, C, V> {
    V get(Object r, Object c);
    V put(R r, C c, V v);
    boolean contains(Object r, Object c);
    Map<C, V> row(R r);
    Map<R, Map<C, V>> rowMap();
    int size();
    void clear();
}
