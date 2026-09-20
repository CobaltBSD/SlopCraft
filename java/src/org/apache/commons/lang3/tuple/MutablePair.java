/* commons-lang3 API subset, written from scratch for SlopCraft. */
package org.apache.commons.lang3.tuple;

public class MutablePair<L, R> extends Pair<L, R> {
    public L left;
    public R right;
    public MutablePair() {}
    public MutablePair(L l, R r) { left = l; right = r; }
    public static <L, R> MutablePair<L, R> of(L l, R r) { return new MutablePair<>(l, r); }
    public L getLeft() { return left; }
    public R getRight() { return right; }
    public void setLeft(L l) { left = l; }
    public void setRight(R r) { right = r; }
    public R setValue(R v) { R o = right; right = v; return o; }
}
