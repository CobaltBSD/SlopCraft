/* commons-lang3 API subset, written from scratch for SlopCraft. */
package org.apache.commons.lang3.tuple;

public final class ImmutablePair<L, R> extends Pair<L, R> {
    public final L left;
    public final R right;
    public ImmutablePair(L l, R r) { left = l; right = r; }
    public static <L, R> ImmutablePair<L, R> of(L l, R r) { return new ImmutablePair<>(l, r); }
    public L getLeft() { return left; }
    public R getRight() { return right; }
    public R setValue(R v) { throw new UnsupportedOperationException(); }
}
