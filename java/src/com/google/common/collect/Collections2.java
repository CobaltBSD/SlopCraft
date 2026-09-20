/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class Collections2 {
    private Collections2() {}
    public static <E> Collection<E> filter(Collection<E> c, com.google.common.base.Predicate<? super E> p) { List<E> l = new ArrayList<>(); for (E e : c) if (p.apply(e)) l.add(e); return l; }
    public static <F, T> Collection<T> transform(Collection<F> c, com.google.common.base.Function<? super F, T> f) { List<T> l = new ArrayList<>(); for (F e : c) l.add(f.apply(e)); return l; }
}
