/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.client.resources;

public class I18n {
    public static String format(String key, Object... args) { return slopcraft.forge.TextJson.format(slopcraft.forge.Native.translate(key), args); }
    public static boolean hasKey(String key) { return slopcraft.forge.Native.hasTranslation(key); }
}
