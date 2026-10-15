/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

import java.util.*;

public abstract class ImmutableList<E> extends ImmutableCollection<E> implements List<E>, RandomAccess {
    ImmutableList() {}
    static final class Impl<E> extends ImmutableList<E> {
        final Object[] a;
        Impl(Object[] a) { this.a = a; }
        @SuppressWarnings("unchecked") public E get(int i) { if (i < 0 || i >= a.length) throw new IndexOutOfBoundsException(); return (E) a[i]; }
        public int size() { return a.length; }
    }
    private static final ImmutableList<Object> EMPTY = new Impl<>(new Object[0]);
    @SuppressWarnings("unchecked") public static <E> ImmutableList<E> of() { return (ImmutableList<E>) EMPTY; }
    public static <E> ImmutableList<E> of(E e) { return make(e); }
    public static <E> ImmutableList<E> of(E a, E b) { return make(a, b); }
    public static <E> ImmutableList<E> of(E a, E b, E c) { return make(a, b, c); }
    public static <E> ImmutableList<E> of(E a, E b, E c, E d) { return make(a, b, c, d); }
    public static <E> ImmutableList<E> of(E a, E b, E c, E d, E e) { return make(a, b, c, d, e); }
    public static <E> ImmutableList<E> of(E a, E b, E c, E d, E e, E f) { return make(a, b, c, d, e, f); }
    @SafeVarargs public static <E> ImmutableList<E> of(E a, E b, E c, E d, E e, E f, E g, E... rest) {
        Object[] all = new Object[7 + rest.length];
        all[0] = a; all[1] = b; all[2] = c; all[3] = d; all[4] = e; all[5] = f; all[6] = g;
        System.arraycopy(rest, 0, all, 7, rest.length);
        return make(all);
    }
    private static <E> ImmutableList<E> make(Object... a) { for (Object o : a) if (o == null) throw new NullPointerException(); return new Impl<>(a); }
    @SuppressWarnings("unchecked") public static <E> ImmutableList<E> copyOf(Iterable<? extends E> it) {
        if (it instanceof ImmutableList) return (ImmutableList<E>) it;
        List<Object> l = new ArrayList<>();
        for (E e : it) l.add(e);
        return make(l.toArray());
    }
    public static <E> ImmutableList<E> copyOf(Collection<? extends E> c) { return copyOf((Iterable<? extends E>) c); }
    public static <E> ImmutableList<E> copyOf(Iterator<? extends E> it) { List<Object> l = new ArrayList<>(); while (it.hasNext()) l.add(it.next()); return make(l.toArray()); }
    public static <E> ImmutableList<E> copyOf(E[] a) { return make(a.clone()); }
    public static <E extends Comparable<? super E>> ImmutableList<E> sortedCopyOf(Iterable<? extends E> it) { List<E> l = new ArrayList<>(); for (E e : it) l.add(e); Collections.sort(l); return copyOf(l); }
    public static <E> ImmutableList<E> sortedCopyOf(Comparator<? super E> c, Iterable<? extends E> it) { List<E> l = new ArrayList<>(); for (E e : it) l.add(e); l.sort(c); return copyOf(l); }
    public static <E> Builder<E> builder() { return new Builder<>(); }
    public abstract E get(int i);
    public UnmodifiableIterator<E> iterator() {
        return new UnmodifiableIterator<E>() {
            int i;
            public boolean hasNext() { return i < size(); }
            public E next() { if (i >= size()) throw new NoSuchElementException(); return get(i++); }
        };
    }
    public int indexOf(Object o) { for (int i = 0; i < size(); i++) if (Objects.equals(get(i), o)) return i; return -1; }
    public int lastIndexOf(Object o) { for (int i = size() - 1; i >= 0; i--) if (Objects.equals(get(i), o)) return i; return -1; }
    public boolean contains(Object o) { return indexOf(o) >= 0; }
    public ListIterator<E> listIterator() { return Collections.unmodifiableList(new ArrayList<>(this)).listIterator(); }
    public ListIterator<E> listIterator(int i) { return Collections.unmodifiableList(new ArrayList<>(this)).listIterator(i); }
    public ImmutableList<E> subList(int from, int to) { return copyOf(new ArrayList<>(this).subList(from, to)); }
    public ImmutableList<E> reverse() { List<E> l = new ArrayList<>(this); Collections.reverse(l); return copyOf(l); }
    public final boolean addAll(int i, Collection<? extends E> c) { throw new UnsupportedOperationException(); }
    public final E set(int i, E e) { throw new UnsupportedOperationException(); }
    public final void add(int i, E e) { throw new UnsupportedOperationException(); }
    public final E remove(int i) { throw new UnsupportedOperationException(); }
    public ImmutableList<E> asList() { return this; }
    public boolean equals(Object o) {
        if (o == this) return true;
        if (!(o instanceof List)) return false;
        List<?> l = (List<?>) o;
        if (l.size() != size()) return false;
        for (int i = 0; i < size(); i++) if (!Objects.equals(get(i), l.get(i))) return false;
        return true;
    }
    public int hashCode() { int h = 1; for (E e : this) h = 31 * h + (e == null ? 0 : e.hashCode()); return h; }
    public static final class Builder<E> extends ImmutableCollection.Builder<E> {
        private final List<Object> l = new ArrayList<>();
        public Builder() {}
        public Builder<E> add(E e) { l.add(Objects.requireNonNull(e)); return this; }
        @SuppressWarnings("unchecked") public Builder<E> add(E... es) { for (E e : es) add(e); return this; }
        public Builder<E> addAll(Iterable<? extends E> es) { for (E e : es) add(e); return this; }
        public Builder<E> addAll(Iterator<? extends E> es) { while (es.hasNext()) add(es.next()); return this; }
        public ImmutableList<E> build() { return make(l.toArray()); }
    }
}
