/* NativeBridge - the engine calls a Forge mod's Java makes, implemented in src/forge/forge_bridge.c and
 * registered with RegisterNatives when the JVM starts. The build against the real libraries only: the build
 * without them has no engine bridge, and the C side checks for this class before it installs one.
 *
 * Worlds are named by (dimension, remote) - remote being World.isRemote, the client's copy - and entities by
 * (dimension, remote, entity id). A block state crosses as its legacy id, id << 4 | meta, which is what vanilla's
 * Block.getStateId computes and what the engine keeps a table for; Registrar keeps the two id spaces apart where
 * they differ (items). */
package slopcraft.forge;

public final class NativeBridge {
    private NativeBridge() {}

    // ---- registration: into the same registries a Lua mod's things go into (src/mods.h), then flush()
    /** a Forge block's states as vanilla's code asks them (Blocks.pushExtra): its properties "name=v|v;..." and their
     *  values per metadata "i,i;...;-" (- a metadata value that is not a state), per-metadata MSF_* flags, fluid kind */
    static native void blockExtra(int id, String props, String values, int[] flags, int fluid);
    static native boolean addBlock(String mod, String name, int wantId, float hardness, float resistance, int light,
                                   String material, String sound, int shape, int handle, String tab,
                                   String props, int callbacks, int tickRate);
    static native boolean addItem(String mod, String name, int maxStack, String blockName, int handle, String tab,
                                  int maxDamage, boolean hasSubtypes);
    static native void creativeSubtypes(int itemId, int[] damages, byte[][] tags);
    static native int spawnMod(int dim, int handle, String vanilla, double x, double y, double z, float yaw, float pitch,
                               double mx, double my, double mz);
    static native double[] move(int dim, boolean remote, int id, int type, double dx, double dy, double dz);
    static native void pose(int dim, boolean remote, int id, float yaw, float pitch, float w, float h, boolean noClip);
    static native void portalCooldown(int dim, boolean remote, int id, int ticks);
    static native byte[] rawNbt(int dim, boolean remote, int id);
    static native void entityTracking(String mod, String name, int range, int freq, boolean velocity);
    static native void entityJavaRender(String mod, String name);
    static native boolean ride(int dim, boolean remote, int id, int vehicle, boolean force);
    static native void entityFlags(String mod, String name, boolean collidable, boolean pushable, boolean solid);
    static native void entityOverrides(String mod, String name, int mask);
    static native int[] riding(int dim, boolean remote, int id);
    /** the engine's count of riding changes (entity.h g_entity_riding_epoch), as memory both sides read */
    static native java.nio.ByteBuffer ridingEpoch();
    static native boolean addEntity(String mod, String name, String baseVanilla, String texture, String translationName, float width, float height,
                                    String category, int eggPrimary, int eggSecondary, int handle);
    /** a mod's biome: name, climate, water colour, and its grass / foliage colour when it is a constant (else -1) */
    static native void addBiome(int id, String name, String registryName, float temperature, float rainfall, int water, int grass, int foliage, boolean snow, boolean rain);
    static native int addDimension(int id, String mod, String name, int generator, String flatPreset, boolean hasSky, boolean surface,
                                   int skyColor, int fogColor, float lightBrightness, boolean respawnHere, int handle);
    static native void addCreativeTab(String mod, String id, String label, String iconItem);
    static native void addSource(String modid, String name, String jarPath);
    static native void flush();
    /** r4: a structure template's NBT from the save's registry numbers to the game's (toWorld false) or back */
    static native byte[] regidsTemplate(byte[] nbt, boolean toWorld);
    static native int blockId(String name);
    static native int itemId(String name);

    // ---- the world
    static native int getState(int dim, boolean remote, int x, int y, int z);
    static native boolean setState(int dim, boolean remote, int x, int y, int z, int legacy, int flags);
    static native boolean rainingAt(int dim, boolean remote, int x, int y, int z);
    /** [seed, world time, total time, raining, thundering, loaded] */
    static native long[] worldInfo(int dim, boolean remote);
    /** {centre x, centre z, diameter, target, time left, world size, damage amount, damage buffer, warning time,
     *  warning distance, valid} - the engine's world border of that world */
    static native double[] worldBorder(int dim, boolean remote);

    // ---- entities
    /** see ENTITY_FIELDS in forge_bridge.c for the layout */
    static native double[] entity(int dim, boolean remote, int id);
    static native void entityInto(int dim, boolean remote, int id, double[] out);
    static native void entityMove(int dim, boolean remote, int id, double x, double y, double z,
                                  double mx, double my, double mz);
    static native boolean entityAttack(int dim, boolean remote, int id, String damageType, float amount);
    static native void entityKill(int dim, boolean remote, int id);
    static native int changeDimension(int dim, int id, int to, boolean portal);
    static native void teleport(int dim, int id, double x, double y, double z, float yaw, float pitch);
    static native void placeInPortal(int dim, int id, float yaw);
    static native boolean placeInExistingPortal(int dim, int id, float yaw);
    static native boolean makePortal(int dim, int id);
    /** [engine item id, count, damage] of the stack in a player's hand (0 main, 1 off) */
    static native int[] held(int dim, boolean remote, int id, int hand);

    // ---- text
    static native String translate(String key);
    static native boolean hasTranslation(String key);

    // ---- a player's inventory: slot 0-35 main, 36-39 armour (feet first), 40 off hand; stacks as NBT (Bridge.stackToNbt)
    public static native byte[] invGet(int dim, boolean remote, int id, int slot);
    public static native void invSet(int dim, boolean remote, int id, int slot, byte[] stack);
    /** a living entity's equipment, slot 0 main hand, 1 off hand, 2-5 feet to head (set: the server's, not a player's) */
    static native byte[] equipment(int dim, boolean remote, int id, int slot);
    static native void setEquipment(int dim, int id, int slot, byte[] stack);

    // ---- screens (Guis): a mod's Container shown to a player, and what the client side needs to draw one
    /** Opens the engine's window for a mod container on the server: layout[i] is Java slot i, >= 0 the mod's own
     *  slot of that ordinal, < 0 the player's inventory slot -1 - layout[i]. The window id, or -1. */
    static native int openWindow(int dim, int playerId, int handle, String modId, int guiId, int x, int y, int z, int[] layout);
    /** Shows a screen on the client: a GuiContainer (container != 0) or any other GuiScreen. */
    static native void showScreen(int handle, boolean container, int windowId, int xSize, int ySize, int[] slots);
    static native int nextWindowId(int dim, int playerId);
    static native int attachWindow(int dim, int playerId, int handle, int windowId, int[] layout);
    static native void closeWindow(int dim, int playerId, boolean send);
    static native void windowProperty(int dim, int playerId, int windowId, int prop, int value);
    static native void closeScreen();
    public static native int fontWidth(String s);
    /** a resource from the engine's resource stack (packs, defaults, mods' assets), or null */
    public static native byte[] assetRead(String namespace, String path);
    public static native boolean keyDown(int lwjglKey);
    public static native void uiSound(String name);
    public static native boolean onClientThread();
    /** the integrated server's thread - or, while the server ticks on the game's thread (as it does with Lua mods
     *  loaded, server_net.c), the game's: code there is the server's own either way */
    public static native boolean onServerThread();
}
