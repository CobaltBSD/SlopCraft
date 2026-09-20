/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class Throwables {
    private Throwables() {}
    public static RuntimeException propagate(Throwable t) {
        if (t instanceof RuntimeException) throw (RuntimeException) t;
        if (t instanceof Error) throw (Error) t;
        throw new RuntimeException(t);
    }
    public static void throwIfUnchecked(Throwable t) {
        if (t instanceof RuntimeException) throw (RuntimeException) t;
        if (t instanceof Error) throw (Error) t;
    }
    public static String getStackTraceAsString(Throwable t) {
        java.io.StringWriter w = new java.io.StringWriter();
        t.printStackTrace(new java.io.PrintWriter(w));
        return w.toString();
    }
    public static Throwable getRootCause(Throwable t) { while (t.getCause() != null) t = t.getCause(); return t; }
}
