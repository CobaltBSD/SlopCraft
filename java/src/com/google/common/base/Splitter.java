/* Guava 21 API subset, written from scratch for SlopCraft. */
package com.google.common.base;

public final class Splitter {
    private final String sep;
    private final boolean omitEmpty, trim;
    private final int limit;
    private Splitter(String sep, boolean omitEmpty, boolean trim, int limit) { this.sep = sep; this.omitEmpty = omitEmpty; this.trim = trim; this.limit = limit; }
    public static Splitter on(String sep) { return new Splitter(sep, false, false, Integer.MAX_VALUE); }
    public static Splitter on(char sep) { return on(String.valueOf(sep)); }
    public Splitter omitEmptyStrings() { return new Splitter(sep, true, trim, limit); }
    public Splitter trimResults() { return new Splitter(sep, omitEmpty, true, limit); }
    public Splitter limit(int n) { return new Splitter(sep, omitEmpty, trim, n); }
    public Iterable<String> split(CharSequence cs) { return splitToList(cs); }
    public java.util.List<String> splitToList(CharSequence cs) {
        java.util.List<String> out = new java.util.ArrayList<>();
        String s = cs.toString();
        int i = 0;
        while (true) {
            int p = out.size() + 1 >= limit ? -1 : s.indexOf(sep, i);
            String part = p < 0 ? s.substring(i) : s.substring(i, p);
            if (trim) part = part.trim();
            if (!(omitEmpty && part.isEmpty())) out.add(part);
            if (p < 0) break;
            i = p + sep.length();
        }
        return out;
    }
}
