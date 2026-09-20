/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class Lists {
    private Lists() {}
    public static <E> ArrayList<E> newArrayList() { return new ArrayList<>(); }
    @SafeVarargs public static <E> ArrayList<E> newArrayList(E... es) { return new ArrayList<>(Arrays.asList(es)); }
    public static <E> ArrayList<E> newArrayList(Iterable<? extends E> it) { ArrayList<E> l = new ArrayList<>(); for (E e : it) l.add(e); return l; }
    public static <E> ArrayList<E> newArrayList(Iterator<? extends E> it) { ArrayList<E> l = new ArrayList<>(); while (it.hasNext()) l.add(it.next()); return l; }
    public static <E> ArrayList<E> newArrayListWithCapacity(int n) { return new ArrayList<>(n); }
    public static <E> ArrayList<E> newArrayListWithExpectedSize(int n) { return new ArrayList<>(n); }
    public static <E> LinkedList<E> newLinkedList() { return new LinkedList<>(); }
    public static <E> LinkedList<E> newLinkedList(Iterable<? extends E> it) { LinkedList<E> l = new LinkedList<>(); for (E e : it) l.add(e); return l; }
    public static <E> java.util.concurrent.CopyOnWriteArrayList<E> newCopyOnWriteArrayList() { return new java.util.concurrent.CopyOnWriteArrayList<>(); }
    public static <E> List<E> reverse(List<E> l) { List<E> r = new ArrayList<>(l); Collections.reverse(r); return r; }
    public static <F, T> List<T> transform(List<F> l, com.google.common.base.Function<? super F, ? extends T> f) { List<T> r = new ArrayList<>(); for (F x : l) r.add(f.apply(x)); return r; }
    public static <E> List<List<E>> partition(List<E> l, int size) { List<List<E>> r = new ArrayList<>(); for (int i = 0; i < l.size(); i += size) r.add(l.subList(i, Math.min(l.size(), i + size))); return r; }
    @SafeVarargs public static <E> List<E> asList(E first, E... rest) { List<E> l = new ArrayList<>(); l.add(first); Collections.addAll(l, rest); return l; }
}
