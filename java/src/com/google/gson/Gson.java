/* Gson 2.8 API subset: tree-model conversions only, written from scratch for SlopCraft. */
package com.google.gson;

public final class Gson {
    public Gson() {}
    public String toJson(JsonElement e) { return e.toString(); }
    public JsonElement toJsonTree(Object o) {
        if (o == null) return JsonNull.INSTANCE;
        if (o instanceof JsonElement) return (JsonElement) o;
        if (o instanceof Number) return new JsonPrimitive((Number) o);
        if (o instanceof Boolean) return new JsonPrimitive((Boolean) o);
        return new JsonPrimitive(String.valueOf(o));
    }
    public String toJson(Object o) { return toJsonTree(o).toString(); }
    @SuppressWarnings("unchecked") public <T> T fromJson(String json, Class<T> c) {
        JsonElement e = new JsonParser().parse(json);
        if (c.isInstance(e)) return (T) e;
        if (c == String.class) return (T) e.getAsString();
        throw new JsonSyntaxException("SlopCraft's Gson subset only reads JSON trees, not " + c.getName());
    }
    @SuppressWarnings("unchecked") public <T> T fromJson(JsonElement e, Class<T> c) {
        if (c.isInstance(e)) return (T) e;
        throw new JsonSyntaxException("SlopCraft's Gson subset only reads JSON trees, not " + c.getName());
    }
}
