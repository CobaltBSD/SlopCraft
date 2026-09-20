/* Forge 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraftforge.fml.relauncher;

public enum Side {
    CLIENT, SERVER;
    public boolean isServer() { return !isClient(); }
    public boolean isClient() { return this == CLIENT; }
}
