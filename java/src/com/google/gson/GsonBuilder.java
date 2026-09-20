/* Gson 2.8 API subset, written from scratch for SlopCraft. */
package com.google.gson;

public final class GsonBuilder {
    public GsonBuilder setPrettyPrinting() { return this; }
    public GsonBuilder disableHtmlEscaping() { return this; }
    public GsonBuilder serializeNulls() { return this; }
    public GsonBuilder registerTypeAdapter(java.lang.reflect.Type t, Object adapter) { return this; }
    public GsonBuilder registerTypeHierarchyAdapter(Class<?> c, Object adapter) { return this; }
    public Gson create() { return new Gson(); }
}
