/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class Strings {
    private Strings() {}
    public static boolean isNullOrEmpty(String s) { return s == null || s.isEmpty(); }
    public static String nullToEmpty(String s) { return s == null ? "" : s; }
    public static String emptyToNull(String s) { return s == null || s.isEmpty() ? null : s; }
    public static String repeat(String s, int n) { StringBuilder b = new StringBuilder(); for (int i = 0; i < n; i++) b.append(s); return b.toString(); }
    public static String padStart(String s, int len, char c) { StringBuilder b = new StringBuilder(); for (int i = s.length(); i < len; i++) b.append(c); return b.append(s).toString(); }
    public static String padEnd(String s, int len, char c) { StringBuilder b = new StringBuilder(s); while (b.length() < len) b.append(c); return b.toString(); }
    static String lenientFormat(String fmt, Object... args) {
        StringBuilder b = new StringBuilder();
        int a = 0, i = 0;
        String f = String.valueOf(fmt);
        while (i < f.length()) {
            int p = f.indexOf("%s", i);
            if (p < 0 || args == null || a >= args.length) break;
            b.append(f, i, p).append(args[a++]);
            i = p + 2;
        }
        b.append(f.substring(Math.min(i, f.length())));
        return b.toString();
    }
}
