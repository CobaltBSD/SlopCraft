/* Missing - FML's missing mappings: RegistryEvent.MissingMappings, as GameData.injectSnapshot posts it before a world
 * opens (src/game.c game_load_world, src/world.c world_missing_read, src/forge/forge_fml.inc). [fgmisc]
 *
 * For each registry with entries the world names and the game does not have now (a block or an item of a mod removed
 * or renamed), Forge's own registry makes the event (ForgeRegistry.getMissingEvent, the Mappings with the world's ids)
 * and Forge's bus posts it; every handler sees getAllMappings, and getMappings is its own mod's, as FML's bus sets the
 * event's mod container for each listener. What each mapping ends with goes back to the engine: DEFAULT (FML asks the
 * player about it), IGNORE, WARN, FAIL, or REMAP with the entry it now is - whose old name then answers to the new
 * entry in Forge's registry as well (ForgeRegistry.addAlias), so a mod looking the old name up finds the new one. */
package slopcraft.forge;

import java.util.LinkedHashMap;
import java.util.Map;

import net.minecraft.util.ResourceLocation;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.RegistryEvent;
import net.minecraftforge.registries.ForgeRegistry;
import net.minecraftforge.registries.IForgeRegistryEntry;
import net.minecraftforge.registries.RegistryManager;

public final class Missing {
    private Missing() {}

    /** forge_fml.inc: one registry's missing names and the world's ids for them; each answer is the action's ordinal,
     *  and for a REMAP "4" then a tab and the target's registry name */
    @SuppressWarnings({"unchecked", "rawtypes"})
    public static String[] post(String registry, String[] names, int[] ids) {
        String[] out = new String[names.length];
        java.util.Arrays.fill(out, "0");
        try {
            ResourceLocation rn = new ResourceLocation(registry);
            ForgeRegistry reg = RegistryManager.ACTIVE.getRegistry(rn);
            if (reg == null) return out;
            Map<ResourceLocation, Integer> map = new LinkedHashMap<>();
            Map<ResourceLocation, Integer> index = new java.util.HashMap<>();
            for (int i = 0; i < names.length; i++) {
                ResourceLocation k = new ResourceLocation(names[i]);
                map.put(k, ids[i]);
                index.put(k, i);
            }
            RegistryEvent.MissingMappings<?> ev = reg.getMissingEvent(rn, map);
            Events.post(ev);
            for (RegistryEvent.MissingMappings.Mapping<?> m : ev.getAllMappings()) {
                Integer i = index.get(m.key);
                if (i == null) continue;
                RegistryEvent.MissingMappings.Action a = m.getAction();
                if (a == RegistryEvent.MissingMappings.Action.REMAP && m.getTarget() != null) {
                    ResourceLocation to = ((IForgeRegistryEntry) m.getTarget()).getRegistryName();
                    if (to == null) continue;
                    out[i] = "4\t" + to;
                    alias(reg, m.key, to);
                } else {
                    out[i] = String.valueOf(a.ordinal());
                }
            }
        } catch (Throwable t) {
            Host.log(1, "forge: RegistryEvent.MissingMappings for " + registry + " failed: " + t);
            Host.logThrowable(t);
        }
        return out;
    }

    /* ForgeRegistry.addAlias, past the registry's freeze: the alias map itself */
    @SuppressWarnings("unchecked")
    private static void alias(ForgeRegistry<?> reg, ResourceLocation from, ResourceLocation to) {
        try {
            java.lang.reflect.Field f = ForgeRegistry.class.getDeclaredField("aliases");
            f.setAccessible(true);
            ((Map<ResourceLocation, ResourceLocation>) f.get(reg)).put(from, to);
        } catch (ReflectiveOperationException | RuntimeException e) {
            Host.log(1, "forge: the alias " + from + " -> " + to + " could not be made: " + e);
        }
    }

    /** forge_fml.inc [r4]: whether Forge's registry of that name has the entry now (a Forge mod's potion, biome,
     *  enchantment, ..., or an entry of a mod's own registry), which a world's missing mappings are read against */
    public static boolean hasEntry(String registry, String name) {
        try {
            ForgeRegistry<?> reg = RegistryManager.ACTIVE.getRegistry(new ResourceLocation(registry));
            return reg != null && reg.containsKey(new ResourceLocation(name));
        } catch (RuntimeException e) {
            return false;
        }
    }

    /** forge_fml.inc: whether Forge has a registry of that name (RegistryManager.ACTIVE: vanilla's and the mods' own),
     *  which a world's save may name */
    public static boolean has(String name) {
        try { return RegistryManager.ACTIVE.getRegistry(new ResourceLocation(name)) != null; }
        catch (RuntimeException e) { return false; }
    }
}
