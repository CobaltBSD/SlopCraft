/* Minecraft 1.12.2's client I18n, bridged to the engine's language table, formatting as vanilla's Locale does. */
package net.minecraft.client.resources;

import java.util.IllegalFormatException;

public class I18n {
    public static String format(String key, Object... args) {
        String s = slopcraft.forge.Bridge.translate(key);
        try { return String.format(s, args); } catch (IllegalFormatException e) { return "Format error: " + s; }
    }
    public static boolean hasKey(String key) { return slopcraft.forge.Bridge.hasTranslation(key); }
}
