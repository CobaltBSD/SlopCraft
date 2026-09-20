/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

@FunctionalInterface
public interface Function<F, T> extends java.util.function.Function<F, T> {
    T apply(F f);
}
