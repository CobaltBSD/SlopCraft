/* Compat - the three places the loader reaches into Forge's own machinery: capability injection, @Config classes,
 * and the registry an @ObjectHolder field names. In the build without libraries those are the small hand-written
 * stand-ins in java/src; java/full has the version for the build against the real Forge classes. */
package slopcraft.forge;

import java.util.List;

import net.minecraftforge.fml.common.discovery.ASMDataTable;
import net.minecraftforge.registries.IForgeRegistry;

final class Compat {
    private Compat() {}

    static void injectCapabilities(ASMDataTable data) {
        net.minecraftforge.common.capabilities.CapabilityManager.INSTANCE.sc_collect(data);
    }

    static void loadConfig(ASMDataTable data, String modid, List<ClassScanner.Info> classes) {
        net.minecraftforge.common.config.ConfigManager.sc_load(modid, classes);
    }

    /** an annotation's values as the ASMDataTable holds them (the full shim's Compat makes FML's EnumHolders) */
    static java.util.Map<String, Object> asmValues(java.util.Map<String, Object> values) { return values; }

    /** an enum constant's name, as the scanner or the ASMDataTable holds it */
    static String enumName(Object o) { return o instanceof ClassScanner.EnumValue ? ((ClassScanner.EnumValue) o).value : String.valueOf(o); }

    static IForgeRegistry<?> registryFor(Class<?> type) {
        return net.minecraftforge.registries.RegistryManager.registryFor(type);
    }
}
