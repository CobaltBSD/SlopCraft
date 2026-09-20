/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util;

import java.util.*;
import org.apache.commons.lang3.Validate;

public class NonNullList<E> extends AbstractList<E> {
    private final List<E> delegate;
    private final E defaultElement;
    public static <E> NonNullList<E> create() { return new NonNullList<>(); }
    public static <E> NonNullList<E> withSize(int size, E fill) {
        Validate.notNull(fill);
        Object[] a = new Object[size];
        Arrays.fill(a, fill);
        @SuppressWarnings("unchecked") List<E> l = (List<E>) Arrays.asList(a);
        return new NonNullList<>(l, fill);
    }
    @SafeVarargs public static <E> NonNullList<E> from(E def, E... elements) { return new NonNullList<>(Arrays.asList(elements), def); }
    protected NonNullList() { this(new ArrayList<>(), null); }
    protected NonNullList(List<E> delegate, E def) { this.delegate = delegate; this.defaultElement = def; }
    public E get(int i) { return delegate.get(i); }
    public E set(int i, E e) { Validate.notNull(e); return delegate.set(i, e); }
    public void add(int i, E e) { Validate.notNull(e); delegate.add(i, e); }
    public E remove(int i) { return delegate.remove(i); }
    public int size() { return delegate.size(); }
    public void clear() {
        if (defaultElement == null) super.clear();
        else for (int i = 0; i < size(); ++i) set(i, defaultElement);
    }
}
