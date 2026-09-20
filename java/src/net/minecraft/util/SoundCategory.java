/* Minecraft 1.12.2 API, written from scratch for SlopCraft. The ordinal is the engine's SC_* id. */
package net.minecraft.util;

import java.util.*;

public enum SoundCategory {
    MASTER("master"), MUSIC("music"), RECORDS("record"), WEATHER("weather"), BLOCKS("block"), HOSTILE("hostile"),
    NEUTRAL("neutral"), PLAYERS("player"), AMBIENT("ambient"), VOICE("voice");
    private final String name;
    SoundCategory(String n) { name = n; }
    public String getName() { return name; }
    public static SoundCategory getByName(String n) { for (SoundCategory c : values()) if (c.name.equals(n)) return c; return null; }
    public static Set<String> getSoundCategoryNames() { Set<String> s = new LinkedHashSet<>(); for (SoundCategory c : values()) s.add(c.name); return s; }
}
