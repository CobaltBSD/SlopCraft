/* Gson 2.8 API subset, written from scratch for SlopCraft. */
package com.google.gson;

import java.util.*;

public final class JsonArray extends JsonElement implements Iterable<JsonElement> {
    private final List<JsonElement> list = new ArrayList<>();
    public JsonArray deepCopy() { JsonArray a = new JsonArray(); for (JsonElement e : list) a.add(e.deepCopy()); return a; }
    public void add(JsonElement e) { list.add(e == null ? JsonNull.INSTANCE : e); }
    public void add(String s) { add(s == null ? JsonNull.INSTANCE : new JsonPrimitive(s)); }
    public void add(Number n) { add(n == null ? JsonNull.INSTANCE : new JsonPrimitive(n)); }
    public void add(Boolean b) { add(b == null ? JsonNull.INSTANCE : new JsonPrimitive(b)); }
    public void addAll(JsonArray a) { list.addAll(a.list); }
    public JsonElement set(int i, JsonElement e) { return list.set(i, e); }
    public boolean remove(JsonElement e) { return list.remove(e); }
    public JsonElement remove(int i) { return list.remove(i); }
    public boolean contains(JsonElement e) { return list.contains(e); }
    public int size() { return list.size(); }
    public JsonElement get(int i) { return list.get(i); }
    public Iterator<JsonElement> iterator() { return list.iterator(); }
    private JsonElement single() { if (list.size() == 1) return list.get(0); throw new IllegalStateException(); }
    public String getAsString() { return single().getAsString(); }
    public int getAsInt() { return single().getAsInt(); }
    public boolean getAsBoolean() { return single().getAsBoolean(); }
    public double getAsDouble() { return single().getAsDouble(); }
    void write(StringBuilder b) { b.append('['); for (int i = 0; i < list.size(); i++) { if (i > 0) b.append(','); list.get(i).write(b); } b.append(']'); }
    public boolean equals(Object o) { return o instanceof JsonArray && list.equals(((JsonArray) o).list); }
    public int hashCode() { return list.hashCode(); }
}
