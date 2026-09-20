/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util.text;

import java.util.*;
import java.util.regex.Pattern;

public enum TextFormatting {
    BLACK("BLACK", '0', 0), DARK_BLUE("DARK_BLUE", '1', 1), DARK_GREEN("DARK_GREEN", '2', 2), DARK_AQUA("DARK_AQUA", '3', 3),
    DARK_RED("DARK_RED", '4', 4), DARK_PURPLE("DARK_PURPLE", '5', 5), GOLD("GOLD", '6', 6), GRAY("GRAY", '7', 7),
    DARK_GRAY("DARK_GRAY", '8', 8), BLUE("BLUE", '9', 9), GREEN("GREEN", 'a', 10), AQUA("AQUA", 'b', 11),
    RED("RED", 'c', 12), LIGHT_PURPLE("LIGHT_PURPLE", 'd', 13), YELLOW("YELLOW", 'e', 14), WHITE("WHITE", 'f', 15),
    OBFUSCATED("OBFUSCATED", 'k', true), BOLD("BOLD", 'l', true), STRIKETHROUGH("STRIKETHROUGH", 'm', true),
    UNDERLINE("UNDERLINE", 'n', true), ITALIC("ITALIC", 'o', true), RESET("RESET", 'r', -1);

    private static final Pattern FORMATTING_CODE_PATTERN = Pattern.compile("(?i)§[0-9A-FK-OR]");
    private final String name;
    private final char formattingCode;
    private final boolean fancyStyling;
    private final String controlString;
    private final int colorIndex;

    TextFormatting(String n, char c, int color) { this(n, c, false, color); }
    TextFormatting(String n, char c, boolean fancy) { this(n, c, fancy, -1); }
    TextFormatting(String n, char c, boolean fancy, int color) { name = n; formattingCode = c; fancyStyling = fancy; colorIndex = color; controlString = "§" + c; }
    public int getColorIndex() { return colorIndex; }
    public boolean isFancyStyling() { return fancyStyling; }
    public boolean isColor() { return !fancyStyling && this != RESET; }
    public String getFriendlyName() { return name().toLowerCase(Locale.ROOT); }
    public String toString() { return controlString; }
    public static String getTextWithoutFormattingCodes(String s) { return s == null ? null : FORMATTING_CODE_PATTERN.matcher(s).replaceAll(""); }
    public static TextFormatting getValueByName(String n) { if (n == null) return null; for (TextFormatting t : values()) if (t.getFriendlyName().equals(n.toLowerCase(Locale.ROOT).replaceAll("[^a-z]", "").replace("darkblue", "dark_blue")) || t.getFriendlyName().equals(n.toLowerCase(Locale.ROOT))) return t; return null; }
    public static TextFormatting fromColorIndex(int i) { if (i < 0) return RESET; for (TextFormatting t : values()) if (t.colorIndex == i) return t; return null; }
    public static Collection<String> getValidValues(boolean colors, boolean fancy) {
        List<String> l = new ArrayList<>();
        for (TextFormatting t : values()) if ((!t.isColor() || colors) && (!t.isFancyStyling() || fancy)) l.add(t.getFriendlyName());
        return l;
    }
}
