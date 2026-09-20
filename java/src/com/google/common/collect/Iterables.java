/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class Iterables {
    private Iterables() {}
    public static int size(Iterable<?> it) { if (it instanceof Collection) return ((Collection<?>) it).size(); int n = 0; for (Object o : it) n++; return n; }
    public static <T> T getFirst(Iterable<? extends T> it, T def) { Iterator<? extends T> i = it.iterator(); return i.hasNext() ? i.next() : def; }
    public static <T> T getLast(Iterable<T> it) { T last = null; boolean any = false; for (T t : it) { last = t; any = true; } if (!any) throw new NoSuchElementException(); return last; }
    public static <T> T getLast(Iterable<? extends T> it, T def) { T last = def; for (T t : it) last = t; return last; }
    public static <T> T get(Iterable<T> it, int i) { int n = 0; for (T t : it) if (n++ == i) return t; throw new IndexOutOfBoundsException(); }
    public static <T> T getOnlyElement(Iterable<T> it) { Iterator<T> i = it.iterator(); T t = i.next(); if (i.hasNext()) throw new IllegalArgumentException(); return t; }
    public static boolean isEmpty(Iterable<?> it) { return !it.iterator().hasNext(); }
    public static <T> boolean any(Iterable<T> it, com.google.common.base.Predicate<? super T> p) { for (T t : it) if (p.apply(t)) return true; return false; }
    public static <T> boolean all(Iterable<T> it, com.google.common.base.Predicate<? super T> p) { for (T t : it) if (!p.apply(t)) return false; return true; }
    public static <T> Iterable<T> filter(Iterable<T> it, com.google.common.base.Predicate<? super T> p) { List<T> l = new ArrayList<>(); for (T t : it) if (p.apply(t)) l.add(t); return l; }
    @SuppressWarnings("unchecked") public static <T> Iterable<T> filter(Iterable<?> it, Class<T> c) { List<T> l = new ArrayList<>(); for (Object t : it) if (c.isInstance(t)) l.add((T) t); return l; }
    public static <F, T> Iterable<T> transform(Iterable<F> it, com.google.common.base.Function<? super F, ? extends T> f) { List<T> l = new ArrayList<>(); for (F x : it) l.add(f.apply(x)); return l; }
    @SafeVarargs public static <T> Iterable<T> concat(Iterable<? extends T>... its) { List<T> l = new ArrayList<>(); for (Iterable<? extends T> i : its) for (T t : i) l.add(t); return l; }
    public static boolean contains(Iterable<?> it, Object o) { for (Object x : it) if (Objects.equals(x, o)) return true; return false; }
    public static <T> T[] toArray(Iterable<? extends T> it, Class<T> c) {
        List<T> l = new ArrayList<>(); for (T t : it) l.add(t);
        @SuppressWarnings("unchecked") T[] a = (T[]) java.lang.reflect.Array.newInstance(c, l.size());
        return l.toArray(a);
    }
}
