/* Minecraft 1.12.2 API (the deprecated server-side I18n), written from scratch for SlopCraft. */
package net.minecraft.util.text.translation;

@Deprecated
public class I18n {
    @Deprecated public static String translateToLocal(String key) { return slopcraft.forge.Native.translate(key); }
    @Deprecated public static String translateToLocalFormatted(String key, Object... args) { return slopcraft.forge.TextJson.format(slopcraft.forge.Native.translate(key), args); }
    @Deprecated public static String translateToFallback(String key) { return slopcraft.forge.Native.translate(key); }
    @Deprecated public static boolean canTranslate(String key) { return slopcraft.forge.Native.hasTranslation(key); }
    public static long getLastTranslationUpdateTimeInMilliseconds() { return 0L; }
}
