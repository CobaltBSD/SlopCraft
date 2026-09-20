/* Gson 2.8 API subset, written from scratch for SlopCraft. */
package com.google.gson;

import java.util.*;

public final class JsonObject extends JsonElement {
    private final LinkedHashMap<String, JsonElement> members = new LinkedHashMap<>();
    public JsonObject deepCopy() { JsonObject o = new JsonObject(); for (Map.Entry<String, JsonElement> e : members.entrySet()) o.add(e.getKey(), e.getValue().deepCopy()); return o; }
    public void add(String k, JsonElement v) { members.put(k, v == null ? JsonNull.INSTANCE : v); }
    public JsonElement remove(String k) { return members.remove(k); }
    public void addProperty(String k, String v) { add(k, v == null ? JsonNull.INSTANCE : new JsonPrimitive(v)); }
    public void addProperty(String k, Number v) { add(k, v == null ? JsonNull.INSTANCE : new JsonPrimitive(v)); }
    public void addProperty(String k, Boolean v) { add(k, v == null ? JsonNull.INSTANCE : new JsonPrimitive(v)); }
    public void addProperty(String k, Character v) { add(k, v == null ? JsonNull.INSTANCE : new JsonPrimitive(v)); }
    public Set<Map.Entry<String, JsonElement>> entrySet() { return members.entrySet(); }
    public Set<String> keySet() { return members.keySet(); }
    public int size() { return members.size(); }
    public boolean has(String k) { return members.containsKey(k); }
    public JsonElement get(String k) { return members.get(k); }
    public JsonPrimitive getAsJsonPrimitive(String k) { return (JsonPrimitive) members.get(k); }
    public JsonArray getAsJsonArray(String k) { return (JsonArray) members.get(k); }
    public JsonObject getAsJsonObject(String k) { return (JsonObject) members.get(k); }
    void write(StringBuilder b) {
        b.append('{');
        boolean first = true;
        for (Map.Entry<String, JsonElement> e : members.entrySet()) {
            if (!first) b.append(',');
            first = false;
            quote(b, e.getKey());
            b.append(':');
            e.getValue().write(b);
        }
        b.append('}');
    }
    static void quote(StringBuilder b, String s) {
        b.append('"');
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '"': b.append("\\\""); break;
                case '\\': b.append("\\\\"); break;
                case '\n': b.append("\\n"); break;
                case '\r': b.append("\\r"); break;
                case '\t': b.append("\\t"); break;
                default: if (c < 0x20) b.append(String.format("\\u%04x", (int) c)); else b.append(c);
            }
        }
        b.append('"');
    }
    public boolean equals(Object o) { return o instanceof JsonObject && members.equals(((JsonObject) o).members); }
    public int hashCode() { return members.hashCode(); }
}
