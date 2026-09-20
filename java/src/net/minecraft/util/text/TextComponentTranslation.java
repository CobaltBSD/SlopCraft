/* Minecraft 1.12.2 API, written from scratch for SlopCraft: translated through the engine's language table. */
package net.minecraft.util.text;

import java.util.*;

public class TextComponentTranslation extends TextComponentBase {
    private final String key;
    private final Object[] formatArgs;
    public TextComponentTranslation(String key, Object... args) {
        this.key = key;
        this.formatArgs = args;
        for (Object o : args) if (o instanceof ITextComponent) ((ITextComponent) o).getStyle().setParentStyle(getStyle());
    }
    protected void initializeFromFormat(String format) {}
    public ITextComponent setStyle(Style s) {
        super.setStyle(s);
        for (Object o : formatArgs) if (o instanceof ITextComponent) ((ITextComponent) o).getStyle().setParentStyle(getStyle());
        return this;
    }
    public String getUnformattedComponentText() {
        String fmt = slopcraft.forge.Native.translate(key);
        StringBuilder b = new StringBuilder();
        int next = 0;
        for (int i = 0; i < fmt.length(); i++) {
            char c = fmt.charAt(i);
            if (c == '%' && i + 1 < fmt.length()) {
                char d = fmt.charAt(i + 1);
                if (d == '%') { b.append('%'); i++; continue; }
                int idx = -1, j = i + 1;
                if (Character.isDigit(d) && j + 2 < fmt.length() + 1 && fmt.indexOf('$', j) == j + 1) { idx = d - '1'; j += 2; }
                if (j < fmt.length() && (fmt.charAt(j) == 's' || fmt.charAt(j) == 'd')) {
                    if (idx < 0) idx = next++;
                    Object a = idx >= 0 && idx < formatArgs.length ? formatArgs[idx] : "";
                    b.append(a instanceof ITextComponent ? ((ITextComponent) a).getUnformattedText() : String.valueOf(a));
                    i = j;
                    continue;
                }
            }
            b.append(c);
        }
        return b.toString();
    }
    public TextComponentTranslation createCopy() {
        Object[] a = new Object[formatArgs.length];
        for (int i = 0; i < a.length; i++) a[i] = formatArgs[i] instanceof ITextComponent ? ((ITextComponent) formatArgs[i]).createCopy() : formatArgs[i];
        TextComponentTranslation c = new TextComponentTranslation(key, a);
        c.setStyle(getStyle().createShallowCopy());
        for (ITextComponent s : getSiblings()) c.appendSibling(s.createCopy());
        return c;
    }
    public boolean equals(Object o) { return this == o || (o instanceof TextComponentTranslation && key.equals(((TextComponentTranslation) o).key) && Arrays.equals(formatArgs, ((TextComponentTranslation) o).formatArgs) && super.equals(o)); }
    public int hashCode() { return 31 * super.hashCode() + key.hashCode(); }
    public String toString() { return "TranslatableComponent{key='" + key + "', args=" + Arrays.toString(formatArgs) + ", siblings=" + siblings + ", style=" + getStyle() + '}'; }
    public String getKey() { return key; }
    public Object[] getFormatArgs() { return formatArgs; }
}
