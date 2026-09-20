/* TextJson - ITextComponent <-> chat JSON (text, translate + with, color, bold..., extra) and String.format-style
 * translation argument substitution (%s, %d, %1$s), written from scratch for SlopCraft. */
package slopcraft.forge;

import com.google.gson.*;
import net.minecraft.util.text.*;

public final class TextJson {
    private TextJson() {}

    public static String format(String fmt, Object... args) {
        try { return String.format(fmt, args); } catch (Exception e) { return fmt; }
    }

    public static String toJson(ITextComponent c) { return toTree(c).toString(); }

    static JsonObject toTree(ITextComponent c) {
        JsonObject o = new JsonObject();
        if (c instanceof TextComponentTranslation) {
            TextComponentTranslation t = (TextComponentTranslation) c;
            o.addProperty("translate", t.getKey());
            if (t.getFormatArgs().length > 0) {
                JsonArray a = new JsonArray();
                for (Object x : t.getFormatArgs()) a.add(x instanceof ITextComponent ? toTree((ITextComponent) x) : new JsonPrimitive(String.valueOf(x)));
                o.add("with", a);
            }
        } else {
            o.addProperty("text", c.getUnformattedComponentText());
        }
        Style s = c.getStyle();
        if (!s.isEmpty()) {
            if (s.getColor() != null) o.addProperty("color", s.getColor().getFriendlyName());
            if (s.getBold()) o.addProperty("bold", true);
            if (s.getItalic()) o.addProperty("italic", true);
            if (s.getUnderlined()) o.addProperty("underlined", true);
            if (s.getStrikethrough()) o.addProperty("strikethrough", true);
            if (s.getObfuscated()) o.addProperty("obfuscated", true);
        }
        if (!c.getSiblings().isEmpty()) {
            JsonArray a = new JsonArray();
            for (ITextComponent x : c.getSiblings()) a.add(toTree(x));
            o.add("extra", a);
        }
        return o;
    }

    public static ITextComponent fromJson(String json) {
        try { return fromTree(new JsonParser().parse(json)); } catch (Exception e) { return new TextComponentString(json); }
    }

    static ITextComponent fromTree(JsonElement e) {
        if (e.isJsonPrimitive()) return new TextComponentString(e.getAsString());
        if (e.isJsonArray()) {
            ITextComponent r = null;
            for (JsonElement x : e.getAsJsonArray()) { ITextComponent c = fromTree(x); if (r == null) r = c; else r.appendSibling(c); }
            return r == null ? new TextComponentString("") : r;
        }
        JsonObject o = e.getAsJsonObject();
        ITextComponent c;
        if (o.has("translate")) {
            Object[] args = new Object[0];
            if (o.has("with")) {
                JsonArray a = o.getAsJsonArray("with");
                args = new Object[a.size()];
                for (int i = 0; i < a.size(); i++) args[i] = a.get(i).isJsonPrimitive() ? a.get(i).getAsString() : fromTree(a.get(i));
            }
            c = new TextComponentTranslation(o.get("translate").getAsString(), args);
        } else c = new TextComponentString(o.has("text") ? o.get("text").getAsString() : "");
        if (o.has("color")) c.getStyle().setColor(TextFormatting.getValueByName(o.get("color").getAsString()));
        if (o.has("bold")) c.getStyle().setBold(o.get("bold").getAsBoolean());
        if (o.has("italic")) c.getStyle().setItalic(o.get("italic").getAsBoolean());
        if (o.has("underlined")) c.getStyle().setUnderlined(o.get("underlined").getAsBoolean());
        if (o.has("strikethrough")) c.getStyle().setStrikethrough(o.get("strikethrough").getAsBoolean());
        if (o.has("obfuscated")) c.getStyle().setObfuscated(o.get("obfuscated").getAsBoolean());
        if (o.has("extra")) for (JsonElement x : o.getAsJsonArray("extra")) c.appendSibling(fromTree(x));
        return c;
    }
}
