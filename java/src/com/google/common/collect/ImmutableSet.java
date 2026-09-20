/* Guava 21 API subset, written from scratch for SlopCraft (insertion ordered). */
package com.google.common.collect;

import java.util.*;

public abstract class ImmutableSet<E> extends ImmutableCollection<E> implements Set<E> {
    ImmutableSet() {}
    static final class Impl<E> extends ImmutableSet<E> {
        final LinkedHashSet<E> s;
        Impl(LinkedHashSet<E> s) { this.s = s; }
        public int size() { return s.size(); }
        public boolean contains(Object o) { return s.contains(o); }
        public UnmodifiableIterator<E> iterator() {
            Iterator<E> it = s.iterator();
            return new UnmodifiableIterator<E>() { public boolean hasNext() { return it.hasNext(); } public E next() { return it.next(); } };
        }
    }
    @SafeVarargs public static <E> ImmutableSet<E> of(E... es) { return copyOf(Arrays.asList(es)); }
    public static <E> ImmutableSet<E> of() { return new Impl<>(new LinkedHashSet<>()); }
    public static <E> ImmutableSet<E> of(E e) { return copyOf(Collections.singletonList(e)); }
    @SuppressWarnings("unchecked") public static <E> ImmutableSet<E> copyOf(Iterable<? extends E> it) {
        if (it instanceof ImmutableSet) return (ImmutableSet<E>) it;
        LinkedHashSet<E> s = new LinkedHashSet<>();
        for (E e : it) s.add(Objects.requireNonNull(e));
        return new Impl<>(s);
    }
    public static <E> ImmutableSet<E> copyOf(Collection<? extends E> c) { return copyOf((Iterable<? extends E>) c); }
    public static <E> ImmutableSet<E> copyOf(E[] a) { return copyOf(Arrays.asList(a)); }
    public static <E> ImmutableSet<E> copyOf(Iterator<? extends E> it) { List<E> l = new ArrayList<>(); while (it.hasNext()) l.add(it.next()); return copyOf(l); }
    public static <E> Builder<E> builder() { return new Builder<>(); }
    public abstract UnmodifiableIterator<E> iterator();
    public boolean equals(Object o) { return o == this || (o instanceof Set && ((Set<?>) o).size() == size() && containsAll((Set<?>) o)); }
    public int hashCode() { int h = 0; for (E e : this) h += e == null ? 0 : e.hashCode(); return h; }
    public static class Builder<E> extends ImmutableCollection.Builder<E> {
        private final LinkedHashSet<E> s = new LinkedHashSet<>();
        public Builder() {}
        public Builder<E> add(E e) { s.add(Objects.requireNonNull(e)); return this; }
        @SuppressWarnings("unchecked") public Builder<E> add(E... es) { for (E e : es) add(e); return this; }
        public Builder<E> addAll(Iterable<? extends E> es) { for (E e : es) add(e); return this; }
        public ImmutableSet<E> build() { return new Impl<>(new LinkedHashSet<>(s)); }
    }
}
