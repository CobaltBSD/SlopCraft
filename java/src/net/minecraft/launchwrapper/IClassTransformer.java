/* LegacyLauncher 1.12 API, written from scratch for SlopCraft: a class transformer (a coremod's), which sees the
 * bytes of every class the game class loader defines and may return different ones. */
package net.minecraft.launchwrapper;

public interface IClassTransformer {
    byte[] transform(String name, String transformedName, byte[] basicClass);
}
