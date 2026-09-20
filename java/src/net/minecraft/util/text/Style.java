/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.text;

import net.minecraft.util.text.event.ClickEvent;
import net.minecraft.util.text.event.HoverEvent;

public class Style {
    private Style parentStyle;
    private TextFormatting color;
    private Boolean bold, italic, underlined, strikethrough, obfuscated;
    private ClickEvent clickEvent;
    private HoverEvent hoverEvent;
    private String insertion;
    private static final Style ROOT = new Style() {
        public TextFormatting getColor() { return null; }
        public boolean getBold() { return false; }
        public boolean getItalic() { return false; }
        public boolean getStrikethrough() { return false; }
        public boolean getUnderlined() { return false; }
        public boolean getObfuscated() { return false; }
        public ClickEvent getClickEvent() { return null; }
        public HoverEvent getHoverEvent() { return null; }
        public String getInsertion() { return null; }
    };
    private Style getParent() { return parentStyle == null ? ROOT : parentStyle; }
    public TextFormatting getColor() { return color == null ? getParent().getColor() : color; }
    public boolean getBold() { return bold == null ? getParent().getBold() : bold; }
    public boolean getItalic() { return italic == null ? getParent().getItalic() : italic; }
    public boolean getStrikethrough() { return strikethrough == null ? getParent().getStrikethrough() : strikethrough; }
    public boolean getUnderlined() { return underlined == null ? getParent().getUnderlined() : underlined; }
    public boolean getObfuscated() { return obfuscated == null ? getParent().getObfuscated() : obfuscated; }
    public boolean isEmpty() { return bold == null && italic == null && strikethrough == null && underlined == null && obfuscated == null && color == null && clickEvent == null && hoverEvent == null && insertion == null; }
    public ClickEvent getClickEvent() { return clickEvent == null ? getParent().getClickEvent() : clickEvent; }
    public HoverEvent getHoverEvent() { return hoverEvent == null ? getParent().getHoverEvent() : hoverEvent; }
    public String getInsertion() { return insertion == null ? getParent().getInsertion() : insertion; }
    public Style setColor(TextFormatting c) { color = c; return this; }
    public Style setBold(Boolean b) { bold = b; return this; }
    public Style setItalic(Boolean b) { italic = b; return this; }
    public Style setStrikethrough(Boolean b) { strikethrough = b; return this; }
    public Style setUnderlined(Boolean b) { underlined = b; return this; }
    public Style setObfuscated(Boolean b) { obfuscated = b; return this; }
    public Style setClickEvent(ClickEvent e) { clickEvent = e; return this; }
    public Style setHoverEvent(HoverEvent e) { hoverEvent = e; return this; }
    public Style setInsertion(String s) { insertion = s; return this; }
    public Style setParentStyle(Style s) { parentStyle = s; return this; }
    public String getFormattingCode() {
        if (isEmpty()) return parentStyle != null ? parentStyle.getFormattingCode() : "";
        StringBuilder b = new StringBuilder();
        if (getColor() != null) b.append(getColor());
        if (getBold()) b.append(TextFormatting.BOLD);
        if (getItalic()) b.append(TextFormatting.ITALIC);
        if (getUnderlined()) b.append(TextFormatting.UNDERLINE);
        if (getObfuscated()) b.append(TextFormatting.OBFUSCATED);
        if (getStrikethrough()) b.append(TextFormatting.STRIKETHROUGH);
        return b.toString();
    }
    public Style createShallowCopy() {
        Style s = new Style();
        s.bold = bold; s.italic = italic; s.strikethrough = strikethrough; s.underlined = underlined; s.obfuscated = obfuscated;
        s.color = color; s.clickEvent = clickEvent; s.hoverEvent = hoverEvent; s.parentStyle = parentStyle; s.insertion = insertion;
        return s;
    }
    public Style createDeepCopy() {
        Style s = new Style();
        s.setBold(getBold()); s.setItalic(getItalic()); s.setStrikethrough(getStrikethrough()); s.setUnderlined(getUnderlined());
        s.setObfuscated(getObfuscated()); s.setColor(getColor()); s.setClickEvent(getClickEvent()); s.setHoverEvent(getHoverEvent());
        s.setInsertion(getInsertion());
        return s;
    }
}
