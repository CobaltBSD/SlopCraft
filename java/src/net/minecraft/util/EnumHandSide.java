/* Minecraft 1.12.2 API, written from scratch for SlopCraft. */
package net.minecraft.util;

public enum EnumHandSide {
    LEFT, RIGHT;
    public EnumHandSide opposite() { return this == LEFT ? RIGHT : LEFT; }
}
