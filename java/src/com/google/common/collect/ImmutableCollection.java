/* Guava 21 API subset, written from scratch for SlopCraft: immutable collections over java.util copies. */
package com.google.common.collect;

import java.util.*;

public abstract class ImmutableCollection<E> extends AbstractCollection<E> implements java.io.Serializable {
    ImmutableCollection() {}
    public final boolean add(E e) { throw new UnsupportedOperationException(); }
    public final boolean remove(Object o) { throw new UnsupportedOperationException(); }
    public final boolean addAll(Collection<? extends E> c) { throw new UnsupportedOperationException(); }
    public final boolean removeAll(Collection<?> c) { throw new UnsupportedOperationException(); }
    public final boolean retainAll(Collection<?> c) { throw new UnsupportedOperationException(); }
    public final void clear() { throw new UnsupportedOperationException(); }
    public ImmutableList<E> asList() { return ImmutableList.copyOf(this); }
    public abstract static class Builder<E> {
        Builder() {}
        public abstract Builder<E> add(E e);
        @SuppressWarnings("unchecked") public Builder<E> add(E... es) { for (E e : es) add(e); return this; }
        public Builder<E> addAll(Iterable<? extends E> es) { for (E e : es) add(e); return this; }
        public Builder<E> addAll(Iterator<? extends E> es) { while (es.hasNext()) add(es.next()); return this; }
        public abstract ImmutableCollection<E> build();
    }
}
