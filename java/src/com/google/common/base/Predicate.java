/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

@FunctionalInterface
public interface Predicate<T> extends java.util.function.Predicate<T> {
    boolean apply(T t);
    default boolean test(T t) { return apply(t); }
}
