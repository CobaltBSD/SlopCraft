/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.collect;

public abstract class UnmodifiableIterator<E> implements java.util.Iterator<E> {
    protected UnmodifiableIterator() {}
    public final void remove() { throw new UnsupportedOperationException(); }
}
