/* Forge 1.12.2 API, written from scratch for SlopCraft: FMLModContainer.constructMod posts it to a mod whose jar is not
 * signed with the certificate its @Mod(certificateFingerprint) names - every mod that names none included, as FML
 * does (slopcraft.forge.ModLoader.fingerprints). */
package net.minecraftforge.fml.common.event;

import java.io.File;
import java.util.Set;

import com.google.common.collect.ImmutableSet;

public class FMLFingerprintViolationEvent extends FMLEvent {
    private final boolean isDirectory;
    private final Set<String> fingerprints;
    private final File source;
    private final String expectedFingerprint;

    public FMLFingerprintViolationEvent(boolean isDirectory, File source, ImmutableSet<String> fingerprints, String expectedFingerprint) {
        super();
        this.isDirectory = isDirectory;
        this.source = source;
        this.fingerprints = fingerprints;
        this.expectedFingerprint = expectedFingerprint;
    }

    public boolean isDirectory() { return isDirectory; }
    public Set<String> getFingerprints() { return fingerprints; }
    public File getSource() { return source; }
    public String getExpectedFingerprint() { return expectedFingerprint; }
}
