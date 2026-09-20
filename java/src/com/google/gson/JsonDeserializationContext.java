/* Gson 2.8 API subset, written from scratch for SlopCraft. */
package com.google.gson;

public interface JsonDeserializationContext {
    <T> T deserialize(JsonElement json, java.lang.reflect.Type typeOfT) throws JsonParseException;
}
