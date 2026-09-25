/* Forge 1.12.2 API, written from scratch for SlopCraft - NOT IMPLEMENTED.
 *
 * Forge's @Config support reads and writes <gamedir>/config/<modid>.cfg and injects the values into the annotated
 * class's static fields. Nothing here does that yet: sc_load only notices that a mod has @Config classes and says
 * so once, so the mod sees its own compiled-in defaults. A mod that only reads its config still works; one that
 * expects the player's edits to take effect does not. */
package net.minecraftforge.common.config;

import java.util.List;
import slopcraft.forge.ClassScanner;
import slopcraft.forge.Host;

public class ConfigManager {
    private ConfigManager() {}
    private static final String ANN = "Lnet/minecraftforge/common/config/Config;";

    /** Called once per mod after it is constructed. */
    public static void sc_load(String modid, List<ClassScanner.Info> classes) {
        if (classes == null) return;
        for (ClassScanner.Info ci : classes) {
            if (ci.annotation(ANN) == null) continue;
            Host.log(1, "forge: mod " + modid + " uses @Config (" + ci.className() + "); SlopCraft does not read or"
                    + " write mod config files yet, so its defaults are used");
            return;
        }
    }
}
