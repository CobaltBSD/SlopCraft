/* Compat, for the build against the real Forge classes: Forge's own capability injection, @Config handling and
 * registry lookup, which the loader drives exactly where FML's does. */
package slopcraft.forge;

import java.util.List;

import net.minecraftforge.common.capabilities.CapabilityManager;
import net.minecraftforge.common.config.Config;
import net.minecraftforge.common.config.ConfigManager;
import net.minecraftforge.fml.common.discovery.ASMDataTable;
import net.minecraftforge.registries.IForgeRegistry;
import net.minecraftforge.registries.IForgeRegistryEntry;
import net.minecraftforge.registries.RegistryManager;

final class Compat {
    private Compat() {}
    private static boolean configScanned;

    /* CapabilityManager.injectCapabilities: every @CapabilityInject field and method gets its Capability once the
     * capability is registered - which is what Forge's own Loader does before construction. */
    static void injectCapabilities(ASMDataTable data) {
        // Forge's own @CapabilityInject fields: FML's scan of the Forge jar finds them; this loader scans only the
        // mods, so they are named here
        String[][] forge = {
            {"net.minecraftforge.items.CapabilityItemHandler", "ITEM_HANDLER_CAPABILITY", "Lnet/minecraftforge/items/IItemHandler;"},
            {"net.minecraftforge.fluids.capability.CapabilityFluidHandler", "FLUID_HANDLER_CAPABILITY", "Lnet/minecraftforge/fluids/capability/IFluidHandler;"},
            {"net.minecraftforge.fluids.capability.CapabilityFluidHandler", "FLUID_HANDLER_ITEM_CAPABILITY", "Lnet/minecraftforge/fluids/capability/IFluidHandlerItem;"},
            {"net.minecraftforge.energy.CapabilityEnergy", "ENERGY", "Lnet/minecraftforge/energy/IEnergyStorage;"},
            {"net.minecraftforge.common.model.animation.CapabilityAnimation", "ANIMATION_CAPABILITY", "Lnet/minecraftforge/common/model/animation/IAnimationStateMachine;"},
        };
        for (String[] f : forge) {
            java.util.Map<String, Object> info = new java.util.HashMap<>();
            info.put("value", ClassScanner.classValue(f[2]));
            data.addASMData("net.minecraftforge.common.capabilities.CapabilityInject", f[0], f[1], info);
        }
        try { CapabilityManager.INSTANCE.injectCapabilities(data); }
        catch (Throwable t) { Host.log(1, "forge: capability injection failed: " + t); }
        // ForgeModContainer.preInit registers them
        registerForge("net.minecraftforge.items.CapabilityItemHandler");
        registerForge("net.minecraftforge.fluids.capability.CapabilityFluidHandler");
        registerForge("net.minecraftforge.common.model.animation.CapabilityAnimation");
        registerForge("net.minecraftforge.energy.CapabilityEnergy");
    }

    private static final java.util.Set<String> REGISTERED = new java.util.HashSet<>();

    private static void registerForge(String cls) {
        if (!REGISTERED.add(cls)) return;
        try { Class.forName(cls).getMethod("register").invoke(null); }
        catch (Throwable t) { Host.log(1, "forge: " + cls + ".register failed: " + t); }
    }

    /* ConfigManager.loadData once, then sync per mod - FMLModContainer.constructMod's order. */
    static void loadConfig(ASMDataTable data, String modid, List<ClassScanner.Info> classes) {
        try {
            if (!configScanned) { ConfigManager.loadData(data); configScanned = true; }
            ConfigManager.sync(modid, Config.Type.INSTANCE);
        } catch (Throwable t) {
            Host.log(1, "forge: config for " + modid + " could not be loaded: " + t);
        }
    }

    /** An annotation's values as FML's ASMDataTable holds them: an enum constant is a ModAnnotation.EnumHolder
     *  (ConfigManager.loadData casts @Config's type to one, FML's AutomaticEventSubscriber reads its sides as them),
     *  in an array too. The scanner's own EnumValue would fail every mod's @Config with a ClassCastException as soon
     *  as one mod names a type. */
    static java.util.Map<String, Object> asmValues(java.util.Map<String, Object> values) {
        java.util.Map<String, Object> out = null;
        for (java.util.Map.Entry<String, Object> e : values.entrySet()) {
            Object v = asmValue(e.getValue());
            if (v == e.getValue()) continue;
            if (out == null) out = new java.util.LinkedHashMap<>(values);
            out.put(e.getKey(), v);
        }
        return out != null ? out : values;
    }

    private static Object asmValue(Object v) {
        if (v instanceof ClassScanner.EnumValue)
            return new net.minecraftforge.fml.common.discovery.asm.ModAnnotation.EnumHolder(((ClassScanner.EnumValue) v).desc, ((ClassScanner.EnumValue) v).value);
        if (v instanceof List) {
            List<Object> l = null;
            List<?> in = (List<?>) v;
            for (int i = 0; i < in.size(); i++) {
                Object o = asmValue(in.get(i));
                if (o == in.get(i)) continue;
                if (l == null) l = new java.util.ArrayList<>(in);
                l.set(i, o);
            }
            return l != null ? l : v;
        }
        return v;
    }

    /** an enum constant's name, as the scanner or the ASMDataTable holds it */
    static String enumName(Object o) {
        if (o instanceof net.minecraftforge.fml.common.discovery.asm.ModAnnotation.EnumHolder)
            return ((net.minecraftforge.fml.common.discovery.asm.ModAnnotation.EnumHolder) o).getValue();
        return o instanceof ClassScanner.EnumValue ? ((ClassScanner.EnumValue) o).value : String.valueOf(o);
    }

    @SuppressWarnings({"unchecked", "rawtypes"})
    static IForgeRegistry<?> registryFor(Class<?> type) {
        if (!IForgeRegistryEntry.class.isAssignableFrom(type)) return null;
        // the registry of the type or of the nearest supertype that has one (a BlockLeaves field is a Block), as
        // Forge's ObjectHolderRef looks it up
        for (Class<?> c = type; c != null && c != Object.class; c = c.getSuperclass()) {
            try {
                IForgeRegistry<?> r = RegistryManager.ACTIVE.getRegistry((Class) c);
                if (r != null) return r;
            } catch (Throwable t) { /* not a registry's type */ }
        }
        return null;
    }
}
