/* Forge 1.12.2 API, written from scratch for SlopCraft (never fired: jar signatures are not checked). */
package net.minecraftforge.fml.common.event;

public class FMLFingerprintViolationEvent extends FMLEvent {
    public final boolean isDirectory = false;
    public final java.util.Set<String> fingerprints = java.util.Collections.emptySet();
    public final java.io.File source = null;
    public final String expectedFingerprint = "";
    public FMLFingerprintViolationEvent() {}
}
