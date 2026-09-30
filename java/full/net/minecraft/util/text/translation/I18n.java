/* Minecraft 1.12.2's server-side I18n, bridged: vanilla reads assets/minecraft/lang/en_us.lang off the class path
 * (LanguageMap), which is not on this one; the engine's language table is the same text. The formatting is
 * vanilla's own - String.format, and "Format error" when the pattern does not fit - so a mod sees exactly what
 * vanilla would show it. */
package net.minecraft.util.text.translation;

import java.util.IllegalFormatException;

@Deprecated
public class I18n {
    @Deprecated public static String translateToLocal(String key) { return slopcraft.forge.Bridge.translate(key); }
    @Deprecated public static String translateToLocalFormatted(String key, Object... args) {
        String s = slopcraft.forge.Bridge.translate(key);
        try { return String.format(s, args); } catch (IllegalFormatException e) { return "Format error: " + s; }
    }
    @Deprecated public static String translateToFallback(String key) { return slopcraft.forge.Bridge.translate(key); }
    @Deprecated public static boolean canTranslate(String key) { return slopcraft.forge.Bridge.hasTranslation(key); }
    public static long getLastTranslationUpdateTimeInMilliseconds() { return 0L; }
}
