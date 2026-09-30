/* LegacyLauncher 1.12 API, written from scratch for SlopCraft: a transformer that also renames classes. */
package net.minecraft.launchwrapper;

public interface IClassNameTransformer {
    String unmapClassName(String name);
    String remapClassName(String name);
}
