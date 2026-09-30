/* Forge 1.12.2 API, written from scratch for SlopCraft: one jar (or directory) mod discovery looked at. */
package net.minecraftforge.fml.common.discovery;

import java.io.File;

public class ModCandidate {
    private final File classPathRoot;
    private final File modContainer;

    public ModCandidate(File classPathRoot, File modContainer, ContainerType sourceType) {
        this.classPathRoot = classPathRoot;
        this.modContainer = modContainer;
    }

    public File getClassPathRoot() { return classPathRoot; }
    public File getModContainer() { return modContainer; }
}
