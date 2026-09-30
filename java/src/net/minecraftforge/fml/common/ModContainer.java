/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.common;

import java.io.File;
import java.util.*;
import net.minecraftforge.fml.common.versioning.ArtifactVersion;

public interface ModContainer {
    enum Disableable { YES, RESTART, NEVER, DEPENDENCIES }
    String getModId();
    String getName();
    String getVersion();
    File getSource();
    ModMetadata getMetadata();
    void bindMetadata(MetadataCollection mc);
    void setEnabledState(boolean enabled);
    Set<ArtifactVersion> getRequirements();
    List<ArtifactVersion> getDependencies();
    List<ArtifactVersion> getDependants();
    String getSortingRules();
    boolean matches(Object mod);
    Object getMod();
    ArtifactVersion getProcessedVersion();
    boolean isImmutable();
    String getDisplayVersion();
    Disableable canBeDisabled();
    Map<String, String> getCustomModProperties();
    Class<?> getCustomResourcePackClass();
    Map<String, String> getSharedModDescriptor();
    String getGuiClassName();
    List<String> getOwnedPackages();
    boolean shouldLoadInEnvironment();
    java.net.URL getUpdateUrl();
    void setClassVersion(int classVersion);
    int getClassVersion();
}
