/* Minecraft 1.12.2 API, written from scratch for SlopCraft. sc_index is the engine material (-1: custom). */
package net.minecraft.block.material;

public class Material {
    public static final Material AIR = new MaterialTransparent(MapColor.AIR).sc(0);
    public static final Material GRASS = new Material(MapColor.GRASS).sc(1);
    public static final Material GROUND = new Material(MapColor.DIRT).sc(2);
    public static final Material WOOD = new Material(MapColor.WOOD).setBurning().sc(3);
    public static final Material ROCK = new Material(MapColor.STONE).setRequiresTool().sc(4);
    public static final Material IRON = new Material(MapColor.IRON).setRequiresTool().sc(5);
    public static final Material ANVIL = new Material(MapColor.IRON).setRequiresTool().setImmovableMobility().sc(6);
    public static final Material WATER = new MaterialLiquid(MapColor.WATER).setNoPushMobility().sc(7);
    public static final Material LAVA = new MaterialLiquid(MapColor.TNT).setNoPushMobility().sc(8);
    public static final Material LEAVES = new Material(MapColor.FOLIAGE).setBurning().setTranslucent().setNoPushMobility().sc(9);
    public static final Material PLANTS = new MaterialLogic(MapColor.FOLIAGE).setNoPushMobility().sc(10);
    public static final Material VINE = new MaterialLogic(MapColor.FOLIAGE).setBurning().setNoPushMobility().setReplaceable().sc(11);
    public static final Material SPONGE = new Material(MapColor.YELLOW).sc(12);
    public static final Material CLOTH = new Material(MapColor.CLOTH).setBurning().sc(13);
    public static final Material FIRE = new MaterialTransparent(MapColor.AIR).setNoPushMobility().sc(14);
    public static final Material SAND = new Material(MapColor.SAND).sc(15);
    public static final Material CIRCUITS = new MaterialLogic(MapColor.AIR).setNoPushMobility().sc(16);
    public static final Material CARPET = new MaterialLogic(MapColor.CLOTH).setBurning().sc(17);
    public static final Material GLASS = new Material(MapColor.AIR).setTranslucent().setAdventureModeExempt().sc(18);
    public static final Material REDSTONE_LIGHT = new Material(MapColor.AIR).setAdventureModeExempt().sc(19);
    public static final Material TNT = new Material(MapColor.TNT).setBurning().setTranslucent().sc(20);
    public static final Material CORAL = new Material(MapColor.FOLIAGE).setNoPushMobility().sc(21);
    public static final Material ICE = new Material(MapColor.ICE).setTranslucent().setAdventureModeExempt().sc(22);
    public static final Material PACKED_ICE = new Material(MapColor.ICE).setAdventureModeExempt().sc(23);
    public static final Material SNOW = new MaterialLogic(MapColor.SNOW).setReplaceable().setTranslucent().setRequiresTool().setNoPushMobility().sc(24);
    public static final Material CRAFTED_SNOW = new Material(MapColor.SNOW).setRequiresTool().sc(25);
    public static final Material CACTUS = new Material(MapColor.FOLIAGE).setTranslucent().setNoPushMobility().sc(26);
    public static final Material CLAY = new Material(MapColor.CLAY).sc(27);
    public static final Material GOURD = new Material(MapColor.FOLIAGE).setNoPushMobility().sc(28);
    public static final Material DRAGON_EGG = new Material(MapColor.FOLIAGE).setNoPushMobility().sc(29);
    public static final Material PORTAL = new MaterialPortal(MapColor.AIR).setImmovableMobility().sc(30);
    public static final Material CAKE = new Material(MapColor.AIR).setNoPushMobility().sc(31);
    public static final Material WEB = new Material(MapColor.CLOTH) { public boolean blocksMovement() { return false; } }.setRequiresTool().setNoPushMobility().sc(32);
    public static final Material PISTON = new Material(MapColor.STONE).setImmovableMobility().sc(33);
    public static final Material BARRIER = new Material(MapColor.AIR).setRequiresTool().setImmovableMobility().sc(34);
    public static final Material STRUCTURE_VOID = new MaterialTransparent(MapColor.AIR).sc(35);

    private boolean canBurn, replaceable, isTranslucent, requiresNoTool = true, isAdventureModeExempt;
    private final MapColor materialMapColor;
    private EnumPushReaction pushReaction = EnumPushReaction.NORMAL;
    public int sc_index = -1;

    public Material(MapColor color) { materialMapColor = color; }
    private Material sc(int i) { sc_index = i; return this; }
    public boolean isLiquid() { return false; }
    public boolean isSolid() { return true; }
    public boolean blocksLight() { return true; }
    public boolean blocksMovement() { return true; }
    private Material setTranslucent() { isTranslucent = true; return this; }
    protected Material setRequiresTool() { requiresNoTool = false; return this; }
    protected Material setBurning() { canBurn = true; return this; }
    public boolean getCanBurn() { return canBurn; }
    public Material setReplaceable() { replaceable = true; return this; }
    public boolean isReplaceable() { return replaceable; }
    public boolean isOpaque() { return !isTranslucent && blocksMovement(); }
    public boolean isToolNotRequired() { return requiresNoTool; }
    public EnumPushReaction getPushReaction() { return pushReaction; }
    protected Material setNoPushMobility() { pushReaction = EnumPushReaction.DESTROY; return this; }
    protected Material setImmovableMobility() { pushReaction = EnumPushReaction.BLOCK; return this; }
    protected Material setAdventureModeExempt() { isAdventureModeExempt = true; return this; }
    public MapColor getMaterialMapColor() { return materialMapColor; }
    /* SlopCraft: the flags the engine needs for a custom material */
    public String sc_flags() {
        return (isLiquid() ? 1 : 0) + "," + (isSolid() ? 1 : 0) + "," + (blocksLight() ? 1 : 0) + "," + (blocksMovement() ? 1 : 0) + ","
            + (isTranslucent ? 1 : 0) + "," + (requiresNoTool ? 0 : 1) + "," + (replaceable ? 1 : 0) + "," + pushReaction.ordinal() + "," + (canBurn ? 1 : 0);
    }
    public static Material sc_byIndex(int i) {
        Material[] all = {AIR, GRASS, GROUND, WOOD, ROCK, IRON, ANVIL, WATER, LAVA, LEAVES, PLANTS, VINE, SPONGE, CLOTH, FIRE, SAND, CIRCUITS, CARPET, GLASS,
            REDSTONE_LIGHT, TNT, CORAL, ICE, PACKED_ICE, SNOW, CRAFTED_SNOW, CACTUS, CLAY, GOURD, DRAGON_EGG, PORTAL, CAKE, WEB, PISTON, BARRIER, STRUCTURE_VOID};
        return i >= 0 && i < all.length ? all[i] : ROCK;
    }
}
