/* Forge 1.12.2 API, written from scratch for SlopCraft - NOT IMPLEMENTED.
 *
 * Forge's capability system lets a mod attach arbitrary interfaces to blocks, items and entities, and @CapabilityInject
 * hands a mod the registered Capability<T> token. None of it is bridged: sc_collect only reports that a mod wanted a
 * capability, and register() records the name so a later getCapability() can say why it found nothing. */
package net.minecraftforge.common.capabilities;

import java.util.LinkedHashSet;
import java.util.Set;
import net.minecraftforge.fml.common.discovery.ASMDataTable;
import slopcraft.forge.Host;

public enum CapabilityManager {
    INSTANCE;

    public final Set<String> sc_wanted = new LinkedHashSet<>();

    public <T> void register(Class<T> type, Object storage, Object factory) {
        sc_wanted.add(type.getName());
    }

    /** Called before the mods are constructed. */
    public void sc_collect(ASMDataTable data) {
        int n = 0;
        for (ASMDataTable.ASMData d : data.getAll("net.minecraftforge.common.capabilities.CapabilityInject")) {
            sc_wanted.add(d.getClassName() + "." + d.getObjectName());
            n++;
        }
        if (n > 0) Host.log(1, "forge: " + n + " @CapabilityInject site(s); SlopCraft has no capability system, so"
                + " they stay null");
    }
}
