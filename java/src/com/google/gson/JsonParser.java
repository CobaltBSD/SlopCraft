/* Gson 2.8 API subset: a lenient JSON reader (comments, trailing commas, unquoted keys), written from scratch. */
package com.google.gson;

public final class JsonParser {
    public JsonElement parse(String json) { return new Reader(json).document(); }
    public JsonElement parse(java.io.Reader r) {
        try {
            StringBuilder b = new StringBuilder();
            char[] buf = new char[4096];
            int n;
            while ((n = r.read(buf)) > 0) b.append(buf, 0, n);
            return parse(b.toString());
        } catch (java.io.IOException e) { throw new JsonParseException(e); }
    }
    private static final class Reader {
        final String s; int i;
        Reader(String s) { this.s = s; }
        JsonElement document() { ws(); if (i >= s.length()) return JsonNull.INSTANCE; JsonElement e = value(); ws(); return e; }
        void ws() {
            while (i < s.length()) {
                char c = s.charAt(i);
                if (c == '/' && i + 1 < s.length() && s.charAt(i + 1) == '/') { while (i < s.length() && s.charAt(i) != '\n') i++; }
                else if (c == '/' && i + 1 < s.length() && s.charAt(i + 1) == '*') { int e = s.indexOf("*/", i + 2); i = e < 0 ? s.length() : e + 2; }
                else if (c == '#') { while (i < s.length() && s.charAt(i) != '\n') i++; }
                else if (Character.isWhitespace(c) || c == '﻿') i++;
                else break;
            }
        }
        JsonSyntaxException err(String m) { return new JsonSyntaxException(m + " at offset " + i); }
        JsonElement value() {
            ws();
            if (i >= s.length()) throw err("unexpected end");
            char c = s.charAt(i);
            if (c == '{') {
                i++;
                JsonObject o = new JsonObject();
                while (true) {
                    ws();
                    if (i < s.length() && s.charAt(i) == '}') { i++; return o; }
                    String k = s.charAt(i) == '"' || s.charAt(i) == '\'' ? string() : bare();
                    ws();
                    if (i >= s.length() || (s.charAt(i) != ':' && s.charAt(i) != '=')) throw err("expected ':'");
                    i++;
                    o.add(k, value());
                    ws();
                    if (i < s.length() && (s.charAt(i) == ',' || s.charAt(i) == ';')) i++;
                    else if (i < s.length() && s.charAt(i) == '}') { i++; return o; }
                    else throw err("expected ',' or '}'");
                }
            }
            if (c == '[') {
                i++;
                JsonArray a = new JsonArray();
                while (true) {
                    ws();
                    if (i < s.length() && s.charAt(i) == ']') { i++; return a; }
                    a.add(value());
                    ws();
                    if (i < s.length() && s.charAt(i) == ',') i++;
                    else if (i < s.length() && s.charAt(i) == ']') { i++; return a; }
                    else throw err("expected ',' or ']'");
                }
            }
            if (c == '"' || c == '\'') return new JsonPrimitive(string());
            String b = bare();
            if (b.equals("true")) return new JsonPrimitive(true);
            if (b.equals("false")) return new JsonPrimitive(false);
            if (b.equals("null")) return JsonNull.INSTANCE;
            try {
                if (b.matches("-?\\d+")) {
                    long l = Long.parseLong(b);
                    if (l >= Integer.MIN_VALUE && l <= Integer.MAX_VALUE) return new JsonPrimitive((int) l);
                    return new JsonPrimitive(l);
                }
                return new JsonPrimitive(Double.parseDouble(b));
            } catch (NumberFormatException e) {
                return new JsonPrimitive(b);
            }
        }
        String bare() {
            int st = i;
            while (i < s.length() && ",:=}]; \t\r\n".indexOf(s.charAt(i)) < 0) i++;
            if (st == i) throw err("unexpected character");
            return s.substring(st, i);
        }
        String string() {
            char q = s.charAt(i++);
            StringBuilder b = new StringBuilder();
            while (i < s.length()) {
                char c = s.charAt(i++);
                if (c == q) return b.toString();
                if (c == '\\' && i < s.length()) {
                    char e = s.charAt(i++);
                    switch (e) {
                        case 'n': b.append('\n'); break;
                        case 't': b.append('\t'); break;
                        case 'r': b.append('\r'); break;
                        case 'b': b.append('\b'); break;
                        case 'f': b.append('\f'); break;
                        case 'u': b.append((char) Integer.parseInt(s.substring(i, i + 4), 16)); i += 4; break;
                        default: b.append(e);
                    }
                } else b.append(c);
            }
            throw err("unterminated string");
        }
    }
}
