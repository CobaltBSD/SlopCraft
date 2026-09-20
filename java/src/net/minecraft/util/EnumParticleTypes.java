/* Minecraft 1.12.2 API, written from scratch for SlopCraft. The ordinal is the particle id the engine uses. */
package net.minecraft.util;

public enum EnumParticleTypes {
    EXPLOSION_NORMAL("explode", 0, true), EXPLOSION_LARGE("largeexplode", 1, true), EXPLOSION_HUGE("hugeexplosion", 2, true),
    FIREWORKS_SPARK("fireworksSpark", 3, false), WATER_BUBBLE("bubble", 4, false), WATER_SPLASH("splash", 5, false),
    WATER_WAKE("wake", 6, false), SUSPENDED("suspended", 7, false), SUSPENDED_DEPTH("depthsuspend", 8, false),
    CRIT("crit", 9, false), CRIT_MAGIC("magicCrit", 10, false), SMOKE_NORMAL("smoke", 11, false),
    SMOKE_LARGE("largesmoke", 12, false), SPELL("spell", 13, false), SPELL_INSTANT("instantSpell", 14, false),
    SPELL_MOB("mobSpell", 15, false), SPELL_MOB_AMBIENT("mobSpellAmbient", 16, false), SPELL_WITCH("witchMagic", 17, false),
    DRIP_WATER("dripWater", 18, false), DRIP_LAVA("dripLava", 19, false), VILLAGER_ANGRY("angryVillager", 20, false),
    VILLAGER_HAPPY("happyVillager", 21, false), TOWN_AURA("townaura", 22, false), NOTE("note", 23, false),
    PORTAL("portal", 24, false), ENCHANTMENT_TABLE("enchantmenttable", 25, false), FLAME("flame", 26, false),
    LAVA("lava", 27, false), FOOTSTEP("footstep", 28, false), CLOUD("cloud", 29, false), REDSTONE("reddust", 30, false),
    SNOWBALL("snowballpoof", 31, false), SNOW_SHOVEL("snowshovel", 32, false), SLIME("slime", 33, false),
    HEART("heart", 34, false), BARRIER("barrier", 35, false), ITEM_CRACK("iconcrack", 36, false, 2),
    BLOCK_CRACK("blockcrack", 37, false, 1), BLOCK_DUST("blockdust", 38, false, 1), WATER_DROP("droplet", 39, false),
    ITEM_TAKE("take", 40, false), MOB_APPEARANCE("mobappearance", 41, true), DRAGON_BREATH("dragonbreath", 42, false),
    END_ROD("endRod", 43, false), DAMAGE_INDICATOR("damageIndicator", 44, true), SWEEP_ATTACK("sweepAttack", 45, true),
    FALLING_DUST("fallingdust", 46, false, 1), TOTEM("totem", 47, false), SPIT("spit", 48, true);

    private final String particleName;
    private final int particleID;
    private final boolean shouldIgnoreRange;
    private final int argumentCount;
    EnumParticleTypes(String name, int id, boolean ignoreRange) { this(name, id, ignoreRange, 0); }
    EnumParticleTypes(String name, int id, boolean ignoreRange, int args) { particleName = name; particleID = id; shouldIgnoreRange = ignoreRange; argumentCount = args; }
    public static java.util.Set<String> getParticleNames() { java.util.Set<String> s = new java.util.LinkedHashSet<>(); for (EnumParticleTypes t : values()) s.add(t.particleName); return s; }
    public String getParticleName() { return particleName; }
    public int getParticleID() { return particleID; }
    public int getArgumentCount() { return argumentCount; }
    public boolean getShouldIgnoreRange() { return shouldIgnoreRange; }
    public boolean hasArguments() { return argumentCount > 0; }
    public static EnumParticleTypes getParticleFromId(int id) { return id >= 0 && id < values().length ? values()[id] : null; }
    public static EnumParticleTypes getByName(String name) { for (EnumParticleTypes t : values()) if (t.particleName.equals(name)) return t; return null; }
}
