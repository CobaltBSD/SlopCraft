/* Gson 2.8 API subset, written from scratch for SlopCraft. */
package com.google.gson;

public final class JsonNull extends JsonElement {
    public static final JsonNull INSTANCE = new JsonNull();
    public JsonNull deepCopy() { return this; }
    void write(StringBuilder b) { b.append("null"); }
    public boolean equals(Object o) { return o instanceof JsonNull; }
    public int hashCode() { return JsonNull.class.hashCode(); }
}
