/* Gson 2.8 API subset, written from scratch for SlopCraft. */
package com.google.gson;

public final class JsonPrimitive extends JsonElement {
    private final Object value;
    public JsonPrimitive(Boolean b) { value = b; }
    public JsonPrimitive(Number n) { value = n; }
    public JsonPrimitive(String s) { value = s; }
    public JsonPrimitive(Character c) { value = String.valueOf(c); }
    public JsonPrimitive deepCopy() { return this; }
    public boolean isBoolean() { return value instanceof Boolean; }
    public boolean isNumber() { return value instanceof Number; }
    public boolean isString() { return value instanceof String; }
    public boolean getAsBoolean() { return isBoolean() ? (Boolean) value : Boolean.parseBoolean(getAsString()); }
    public Number getAsNumber() { return value instanceof String ? new java.math.BigDecimal((String) value) : (Number) value; }
    public String getAsString() { return value instanceof Number ? numberString() : String.valueOf(value); }
    private String numberString() { Number n = (Number) value; double d = n.doubleValue(); return d == Math.rint(d) && Math.abs(d) < 1e15 ? String.valueOf((long) d) : n.toString(); }
    public double getAsDouble() { return isNumber() ? getAsNumber().doubleValue() : Double.parseDouble(getAsString()); }
    public float getAsFloat() { return isNumber() ? getAsNumber().floatValue() : Float.parseFloat(getAsString()); }
    public long getAsLong() { return isNumber() ? getAsNumber().longValue() : Long.parseLong(getAsString()); }
    public int getAsInt() { return isNumber() ? getAsNumber().intValue() : Integer.parseInt(getAsString()); }
    public byte getAsByte() { return (byte) getAsInt(); }
    public short getAsShort() { return (short) getAsInt(); }
    void write(StringBuilder b) {
        if (value instanceof String) JsonObject.quote(b, (String) value);
        else if (value instanceof Number) b.append(numberString());
        else b.append(value);
    }
    public boolean equals(Object o) { return o instanceof JsonPrimitive && value.equals(((JsonPrimitive) o).value); }
    public int hashCode() { return value.hashCode(); }
}
