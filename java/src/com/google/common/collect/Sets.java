/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public final class Sets {
    private Sets() {}
    public static <E> HashSet<E> newHashSet() { return new HashSet<>(); }
    @SafeVarargs public static <E> HashSet<E> newHashSet(E... es) { return new HashSet<>(Arrays.asList(es)); }
    public static <E> HashSet<E> newHashSet(Iterable<? extends E> it) { HashSet<E> s = new HashSet<>(); for (E e : it) s.add(e); return s; }
    public static <E> HashSet<E> newHashSetWithExpectedSize(int n) { return new HashSet<>(Math.max(16, n * 4 / 3 + 1)); }
    public static <E> LinkedHashSet<E> newLinkedHashSet() { return new LinkedHashSet<>(); }
    public static <E> LinkedHashSet<E> newLinkedHashSet(Iterable<? extends E> it) { LinkedHashSet<E> s = new LinkedHashSet<>(); for (E e : it) s.add(e); return s; }
    public static <E extends Comparable> TreeSet<E> newTreeSet() { return new TreeSet<>(); }
    public static <E> TreeSet<E> newTreeSet(Comparator<? super E> c) { return new TreeSet<>(c); }
    public static <E> Set<E> newIdentityHashSet() { return Collections.newSetFromMap(new IdentityHashMap<>()); }
    public static <E extends Enum<E>> EnumSet<E> newEnumSet(Iterable<E> it, Class<E> c) { EnumSet<E> s = EnumSet.noneOf(c); for (E e : it) s.add(e); return s; }
    public static <E> Set<E> newConcurrentHashSet() { return Collections.newSetFromMap(new java.util.concurrent.ConcurrentHashMap<>()); }
    public static <E> Set<E> union(Set<? extends E> a, Set<? extends E> b) { Set<E> s = new LinkedHashSet<>(a); s.addAll(b); return s; }
    public static <E> Set<E> intersection(Set<E> a, Set<?> b) { Set<E> s = new LinkedHashSet<>(a); s.retainAll(b); return s; }
    public static <E> Set<E> difference(Set<E> a, Set<?> b) { Set<E> s = new LinkedHashSet<>(a); s.removeAll(b); return s; }
}
