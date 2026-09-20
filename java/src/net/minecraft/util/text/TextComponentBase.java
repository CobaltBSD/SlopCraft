/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.text;

import java.util.*;

public abstract class TextComponentBase implements ITextComponent {
    protected List<ITextComponent> siblings = new ArrayList<>();
    private Style style;
    public ITextComponent appendSibling(ITextComponent c) { c.getStyle().setParentStyle(getStyle()); siblings.add(c); return this; }
    public List<ITextComponent> getSiblings() { return siblings; }
    public ITextComponent appendText(String s) { return appendSibling(new TextComponentString(s)); }
    public ITextComponent setStyle(Style s) { style = s; for (ITextComponent c : siblings) c.getStyle().setParentStyle(getStyle()); return this; }
    public Style getStyle() {
        if (style == null) { style = new Style(); for (ITextComponent c : siblings) c.getStyle().setParentStyle(style); }
        return style;
    }
    public Iterator<ITextComponent> iterator() {
        List<ITextComponent> all = new ArrayList<>();
        all.add(this);
        for (ITextComponent c : siblings) for (ITextComponent d : c) all.add(d);
        return all.iterator();
    }
    public final String getUnformattedText() { StringBuilder b = new StringBuilder(); for (ITextComponent c : this) b.append(c.getUnformattedComponentText()); return b.toString(); }
    public final String getFormattedText() {
        StringBuilder b = new StringBuilder();
        for (ITextComponent c : this) {
            String s = c.getUnformattedComponentText();
            if (!s.isEmpty()) { b.append(c.getStyle().getFormattingCode()).append(s).append(TextFormatting.RESET); }
        }
        return b.toString();
    }
    public static Iterator<ITextComponent> createDeepCopyIterator(Iterable<ITextComponent> it) {
        List<ITextComponent> l = new ArrayList<>();
        for (ITextComponent c : it) { ITextComponent d = c.createCopy(); d.setStyle(d.getStyle().createDeepCopy()); l.add(d); }
        return l.iterator();
    }
    public boolean equals(Object o) { return this == o || (o instanceof TextComponentBase && siblings.equals(((TextComponentBase) o).siblings) && getStyle().equals(((TextComponentBase) o).getStyle())); }
    public int hashCode() { return 31 * getStyle().hashCode() + siblings.hashCode(); }
    public String toString() { return "BaseComponent{style=" + style + ", siblings=" + siblings + '}'; }
}
