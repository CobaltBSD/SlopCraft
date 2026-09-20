/* commons-lang3 API subset, written from scratch for SlopCraft. */
package org.apache.commons.lang3;

public class StringUtils {
    public static final String EMPTY = "";
    public static boolean isEmpty(CharSequence s) { return s == null || s.length() == 0; }
    public static boolean isNotEmpty(CharSequence s) { return !isEmpty(s); }
    public static boolean isBlank(CharSequence s) { return s == null || s.toString().trim().isEmpty(); }
    public static boolean isNotBlank(CharSequence s) { return !isBlank(s); }
    public static String capitalize(String s) { return isEmpty(s) ? s : Character.toTitleCase(s.charAt(0)) + s.substring(1); }
    public static String uncapitalize(String s) { return isEmpty(s) ? s : Character.toLowerCase(s.charAt(0)) + s.substring(1); }
    public static String join(Iterable<?> it, String sep) { StringBuilder b = new StringBuilder(); for (Object o : it) { if (b.length() > 0) b.append(sep); b.append(o); } return b.toString(); }
    public static String join(Object[] a, String sep) { return join(java.util.Arrays.asList(a), sep); }
    public static String repeat(String s, int n) { StringBuilder b = new StringBuilder(); for (int i = 0; i < n; i++) b.append(s); return b.toString(); }
    public static String repeat(char c, int n) { return repeat(String.valueOf(c), n); }
    public static String trim(String s) { return s == null ? null : s.trim(); }
    public static boolean equals(CharSequence a, CharSequence b) { return a == null ? b == null : b != null && a.toString().equals(b.toString()); }
    public static boolean containsIgnoreCase(CharSequence s, CharSequence t) { return s != null && t != null && s.toString().toLowerCase().contains(t.toString().toLowerCase()); }
    public static String abbreviate(String s, int max) { return s == null || s.length() <= max ? s : s.substring(0, Math.max(0, max - 3)) + "..."; }
    public static String defaultString(String s) { return s == null ? "" : s; }
    public static String defaultIfEmpty(String s, String d) { return isEmpty(s) ? d : s; }
    public static String leftPad(String s, int n, char c) { StringBuilder b = new StringBuilder(); for (int i = s.length(); i < n; i++) b.append(c); return b.append(s).toString(); }
    public static String[] split(String s, String sep) { return s == null ? null : s.split(java.util.regex.Pattern.quote(sep)); }
}
