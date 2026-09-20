/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.text;

public class TextComponentString extends TextComponentBase {
    private final String text;
    public TextComponentString(String text) { this.text = text; }
    public String getText() { return text; }
    public String getUnformattedComponentText() { return text; }
    public TextComponentString createCopy() {
        TextComponentString c = new TextComponentString(text);
        c.setStyle(getStyle().createShallowCopy());
        for (ITextComponent s : getSiblings()) c.appendSibling(s.createCopy());
        return c;
    }
    public boolean equals(Object o) { return this == o || (o instanceof TextComponentString && text.equals(((TextComponentString) o).getText()) && super.equals(o)); }
    public String toString() { return "TextComponent{text='" + text + "', siblings=" + siblings + ", style=" + getStyle() + '}'; }
}
