/* commons-lang3 API subset, written from scratch for SlopCraft. */
package org.apache.commons.lang3.tuple;

public abstract class Pair<L, R> implements java.util.Map.Entry<L, R>, Comparable<Pair<L, R>>, java.io.Serializable {
    public static <L, R> Pair<L, R> of(L l, R r) { return new ImmutablePair<>(l, r); }
    public abstract L getLeft();
    public abstract R getRight();
    public final L getKey() { return getLeft(); }
    public R getValue() { return getRight(); }
    public boolean equals(Object o) { return o instanceof java.util.Map.Entry && java.util.Objects.equals(getKey(), ((java.util.Map.Entry<?, ?>) o).getKey()) && java.util.Objects.equals(getValue(), ((java.util.Map.Entry<?, ?>) o).getValue()); }
    public int hashCode() { return java.util.Objects.hashCode(getKey()) ^ java.util.Objects.hashCode(getValue()); }
    public String toString() { return "(" + getLeft() + "," + getRight() + ")"; }
    @SuppressWarnings("unchecked") public int compareTo(Pair<L, R> o) {
        int c = ((Comparable<Object>) getLeft()).compareTo(o.getLeft());
        return c != 0 ? c : ((Comparable<Object>) getRight()).compareTo(o.getRight());
    }
}
