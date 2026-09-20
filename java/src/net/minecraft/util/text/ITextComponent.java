/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.text;

import java.util.List;

public interface ITextComponent extends Iterable<ITextComponent> {
    ITextComponent setStyle(Style style);
    Style getStyle();
    ITextComponent appendText(String text);
    ITextComponent appendSibling(ITextComponent component);
    String getUnformattedComponentText();
    String getUnformattedText();
    String getFormattedText();
    List<ITextComponent> getSiblings();
    ITextComponent createCopy();

    class Serializer {
        public static String componentToJson(ITextComponent c) { return slopcraft.forge.TextJson.toJson(c); }
        public static ITextComponent jsonToComponent(String json) { return slopcraft.forge.TextJson.fromJson(json); }
    }
}
