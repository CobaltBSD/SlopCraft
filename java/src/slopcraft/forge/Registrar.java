/* Registrar - where the Java half of the Forge layer would meet SlopCraft's own registries. NOT IMPLEMENTED.
 *
 * Forge's contract is that a mod's blocks, items, biomes, enchantments, potions, sound events, entity entries and
 * recipes are created during RegistryEvent.Register<T> and thereafter behave exactly like vanilla's: they are in
 * Block.REGISTRY, they have ids in the save format and on the wire, they are meshed and rendered, they tick, they
 * drop. SlopCraft's registries are C tables (src/block.c, src/item.c, src/entity_types.c, ...) sized at compile
 * time and indexed by numeric id, and nothing crosses the boundary yet - so:
 *
 *   importVanilla()      would fill Blocks/Items/Biomes/... with wrappers around the C tables. Does nothing.
 *   fireRegistryEvents() posts NewRegistry so a mod's own registries are created, and would post one Register<T>
 *                        per registry with a live IForgeRegistry behind it. It posts NewRegistry and warns.
 *   afterInit()          would freeze the registries and hand the C side the new content. Does nothing.
 *
 * A mod therefore loads, is constructed and receives its whole lifecycle, but anything it registers is dropped.
 * See docs/manual/ch/19-forge.tex for what making this real would take and why it is the hard part. */
package slopcraft.forge;

import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.RegistryEvent;

public final class Registrar {
    private Registrar() {}
    private static boolean warned;

    /** Publishes the engine's own blocks, items and so on to the Java side. */
    public static void importVanilla() {}

    /** @param afterResources false between preInit and init, true just before init (the recipe registry). */
    public static void fireRegistryEvents(boolean afterResources) {
        if (afterResources) return;
        MinecraftForge.EVENT_BUS.post(new RegistryEvent.NewRegistry());
        if (!warned) {
            warned = true;
            Host.log(1, "forge: registries are not bridged - blocks, items, entities and recipes a mod registers"
                    + " are ignored (see the manual, Forge compatibility)");
        }
    }

    /** Called after loadComplete: freeze the registries, resolve ids, hand the result to the engine. */
    public static void afterInit() {}

    /** whether a Lua mod has this id (the full shim asks the engine; ModLoader leaves such a Forge mod out) */
    public static boolean engineModId(String id) { return false; }
}
