/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common.versioning;

public interface ArtifactVersion extends Comparable<ArtifactVersion> {
    String getLabel();
    String getVersionString();
    boolean containsVersion(ArtifactVersion source);
    String getRangeString();
}
