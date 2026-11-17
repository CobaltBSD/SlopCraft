/* Engine - the engine facts and services the newer parts of the bridge share (src/forge/forge_ext.c registers the
 * natives): the session's player, and running a task a mod schedules. */
package slopcraft.forge;

import java.util.concurrent.Callable;

import com.google.common.util.concurrent.ListenableFuture;
import com.google.common.util.concurrent.ListenableFutureTask;

public final class Engine {
    private Engine() {}

    static volatile boolean wired;

    static native String nPlayerName();
    static native String nPlayerUuid();
    static native int nKeyRegister(String name, String category, int defaultCode);
    static native boolean nKeyDown(int handle);
    static native boolean nKeyConsume(int handle);
    static native int nKeyCode(int handle);
    static native void nKeySetCode(int handle, int code);
    static native String nKeyDisplayName(int code);
    static native int[] nOptions();
    static native String nLanguage();
    static native int[] nClientPlayer();
    static native int nPermLevel(int eid);
    static native int[] nScaled();
    static native String nWorldDir(int dim);
    static native long[] nEntityUuid(int dim, boolean remote, int id);
    static native String nEntityName(int dim, boolean remote, int id);
    static native void nExplode(int dim, boolean remote, int exploder, double x, double y, double z, float size, boolean fire, boolean smoke);
    static native int[] nServerDims();
    static native int[] nServerPlayers();
    static native int[] nPlayerByName(String name);
    static native int nRedstone(int dim, boolean remote, int x, int y, int z, int what, int facing);
    static native void nPlaySound(String event, float x, float y, float z, float volume, float pitch, int category, boolean ui);
    static native void nWorld(int dim, boolean remote, int what, int x, int y, int z, int block, int x2, int y2, int z2, boolean has2);
    static native int[] nState();
    static native float[] nAbilities(int dim, boolean remote, int id);
    static native void nXpLevel(int dim, boolean remote, int id, int levels);
    static native int nEntityInt(int dim, boolean remote, int id, String key, boolean set, int value);
    static native float nEntityFloat(int dim, boolean remote, int id, String key, boolean set, float value);
    static native void nReloadRenderers();
    static native int nClientStat(String name);
    static native void nLangInject(String key, String value);
    static native void nPacksChanged(int count);
    static native void nReloadResources();
    static native boolean nOpenEngineScreen(String simpleName, String arg);
    /** r4: the engine's container screen of a window type ("minecraft:crafting_table") over a container the client
     *  made itself, under its window id */
    static native boolean nOpenLocalWindow(String type, int windowId, String title);
    /** r4: Minecraft.updateDisplay - a GUI recording ({ops, strings}) drawn over the window, then the frame swapped */
    static native void nPresent(Object[] recording);
    public static void present(Object[] recording) {
        try { if (wired) nPresent(recording); }
        catch (UnsatisfiedLinkError e) { /* an older engine: nothing is presented */ }
    }
    public static boolean openLocalWindow(String type, int windowId, String title) {
        try { return wired && nOpenLocalWindow(type, windowId, title); }
        catch (UnsatisfiedLinkError e) { return false; }   // an older engine: the mod's own drawing of it
    }
    /** the engine's own screen for one of vanilla's classes (GuiOptions, GuiScreenOptionsSounds ...) */
    public static boolean openEngineScreen(String simpleName) { return openEngineScreen(simpleName, null); }
    /** the engine's screen of vanilla's class simpleName (arg: a chat screen's text) */
    public static boolean openEngineScreen(String simpleName, String arg) { return wired && nOpenEngineScreen(simpleName, arg); }
    private static volatile boolean resourceReload;
    /** Minecraft.refreshResources after start-up: the engine's whole reload, run at the next client tick */
    public static void requestResourceReload() { resourceReload = true; }
    /** Events.tick, on the game thread */
    static void runResourceReload() { if (resourceReload && wired) { resourceReload = false; nReloadResources(); } }
    /** Minecraft.defaultResourcePacks changed: how many packs the engine asks before a mod's jar */
    public static void packsChanged(int count) { if (wired) nPacksChanged(count); }

    /** an entity's float of the engine's state by name (a boat's damage) */
    public static float entityFloat(net.minecraft.entity.Entity e, String key) {
        return on(e) ? nEntityFloat(e.world.sc_dim, e.world.isRemote, e.sc_id, key, false, 0.0F) : 0.0F;
    }
    public static void setEntityFloat(net.minecraft.entity.Entity e, String key, float value) {
        if (on(e)) nEntityFloat(e.world.sc_dim, e.world.isRemote, e.sc_id, key, true, value);
    }
    /** RenderGlobal.loadRenderers: the world being drawn built again */
    public static void reloadRenderers() { if (wired) nReloadRenderers(); }
    /** the client's statistic by its name, as the server last sent it */
    public static int clientStat(String name) { return wired && name != null ? nClientStat(name) : 0; }
    /** LanguageMap.inject: one translation into the engine's table, kept across reloads */
    /** Forge's own strings - its config screens' buttons and tooltips, FML's messages - from its universal jar
     *  (assets/forge/lang/en_US.lang, on the class path in vanilla-resources.jar), which vanilla reads as the forge
     *  domain's language file; the engine's table gets them as a mod's injected lines, kept through a reload */
    static void forgeLang() {
        try (java.io.InputStream in = Engine.class.getResourceAsStream("/assets/forge/lang/en_US.lang")) {
            if (in != null) net.minecraft.util.text.translation.LanguageMap.inject(in);
        } catch (Throwable t) {
            Host.log(1, "forge: reading Forge's language file: " + t);
        }
    }

    public static void langInject(String key, String value) { if (wired && key != null && value != null) nLangInject(key, value); }
    static native String nEntityKind(int dim, boolean remote, int id);
    static native void nChat(int dim, boolean remote, int id, String json, boolean actionBar);
    static native int[] nEntitiesIn(int dim, boolean remote, int except, double x0, double y0, double z0, double x1, double y1, double z1);
    static native void nSound(int dim, boolean remote, int except, double x, double y, double z, String name, int category, float volume, float pitch);
    static native void nEvent(int dim, boolean remote, int except, int type, int x, int y, int z, int data);
    static native void nParticle(int dim, boolean remote, int type, double x, double y, double z, double vx, double vy, double vz, int param);
    static native void nServerParticles(int dim, int type, boolean longDistance, double x, double y, double z, int count,
                                        double dx, double dy, double dz, double speed, int param, int player);
    static native int nSpawnItem(int dim, boolean remote, double x, double y, double z, byte[] stack, double mx, double my, double mz, int delay);
    static native int nSpawnXp(int dim, double x, double y, double z, int value);
    static native int nLightning(int dim, double x, double y, double z, boolean effectOnly);
    static native void nFire(int dim, boolean remote, int id, int seconds);
    static native int[] nPotion(int dim, boolean remote, int id, int op, int potion, int duration, int amplifier, boolean ambient, boolean particles);
    static native int nLight(int dim, boolean remote, int x, int y, int z, int what);
    static native void nSetAbilities(int dim, boolean remote, int id, int flags);
    static native float[] nFood(int dim, boolean remote, int id, int op, float a, float b);
    static native int nGive(int dim, boolean remote, int id, byte[] stack);
    static native boolean nDestroy(int dim, boolean remote, int x, int y, int z, boolean drop);
    static native void nSchedule(int dim, boolean remote, int x, int y, int z, int block, int delay, int priority);
    static native double[] nRay(int dim, boolean remote, double x0, double y0, double z0, double x1, double y1, double z1, boolean liquids, boolean ignoreNoBox);
    static native int nDifficulty(int dim, boolean remote);
    static native void nXp(int dim, boolean remote, int id, int amount);
    static native String nGameRule(int dim, boolean remote, String name);
    static native int nBiome(int dim, boolean remote, int x, int z);
    static native String nClipboard(String set);
    static native void nOverlayMessage(String text, boolean animate);
    static native int[] nVillage(int dim, int x, int y, int z, int radius, int id);
    static native int[] nVillageIds(int dim);
    static native String[] nPlayerList();
    static native void nDynamicTexture(String name, int w, int h, int[] argb);
    /** a mod's pixels (ARGB) as the engine's texture of that name (DynamicTexture, TextureUtil.uploadTexture) */
    /** a texture of a mod's pixels into the engine - now on the game's thread once its GL context exists, and at the
     *  next drawing pass otherwise (a DynamicTexture a renderer's class makes as it loads, before the window) */
    public static void dynamicTexture(String name, int w, int h, int[] argb) {
        if (!wired || name == null || argb == null) return;
        if (slopcraft.forge.client.GLBridge.init()) nDynamicTexture(name, w, h, argb);
        else slopcraft.forge.client.Textures.upload(name, w, h, argb);
    }
    static native void nForceChunk(int dim, int cx, int cz, boolean on);
    /** ForgeChunkManager's forced chunks: kept loaded and ticking by the engine (slopcraft.forge.ChunkLoading) */
    public static void forceChunk(net.minecraft.world.World w, int cx, int cz, boolean on) { if (on(w) && !w.isRemote) nForceChunk(w.sc_dim, cx, cz, on); }
    static native void nForcedMerge(int dim);
    /** forcedchunks.dat as ForgeChunkManager.saveWorld wrote it gets the Lua mods' tickets back (vanilla's IO thread) */
    public static void forcedMerge(net.minecraft.world.World w) { if (on(w) && !w.isRemote) nForcedMerge(w.sc_dim); }
    static native String[] nChatGui(int op, String text, int id);
    /** the client's chat (GuiNewChat): forge_ext.c n_chat_gui */
    public static String[] chatGui(int op, String text, int id) { return wired ? nChatGui(op, text, id) : null; }
    static native long nChunkInhabited(int dim, boolean remote, int cx, int cz);
    static native int[] nChunkEntry(int dim, int cx, int cz);
    static native int nCreativeTab();
    /** the creative screen's selected tab (CreativeTabs index) */
    public static int creativeTab() { return wired ? nCreativeTab() : 0; }
    static native byte[] nScreenSlot(int slot);
    /** what slot n of the engine's open container screen holds (its NBT, empty for nothing); null: no such slot */
    public static byte[] screenSlot(int slot) { return wired ? nScreenSlot(slot) : null; }
    static native Object[] nScreenButtons();
    static native void nSetScreenButtons(int[] data, String[] labels);
    /** [forgegui] the engine screen's own buttons (GuiScreen.buttonList's vanilla part): {int[] (serial, id, x, y,
     *  width, height, enabled, visible) each, String[] labels}; null without a screen */
    public static Object[] screenButtons() { return wired ? nScreenButtons() : null; }
    /** ... and set back as a mod left them: the buttons given, by serial, in that order; the others removed */
    public static void setScreenButtons(int[] data, String[] labels) { if (wired) nSetScreenButtons(data, labels); }
    static native Object[] nBossBars();
    /** [forgegui] the boss bars the engine's HUD drew in its last frame (GuiBossOverlay.mapBossInfos):
     *  {long[] uuid (most, least) each, String[] names, float[] percents, int[] (colour, overlay, flags) each} */
    public static Object[] bossBars() { return wired ? nBossBars() : null; }
    static native void nTicketEvent(boolean force, int dim, int cx, int cz, String mod, int type);
    /** [forgegui] a Forge mod's ticket forced or unforced a chunk: the Lua mods' ForceChunkEvent / UnforceChunkEvent */
    public static void ticketEvent(boolean force, int dim, int cx, int cz, String mod, int type) {
        if (wired) nTicketEvent(force, dim, cx, cz, mod, type);
    }
    /** the server's PlayerChunkMap entry of a chunk: {sent to its players (0/1), their entity ids...}; null: none */
    public static int[] chunkEntry(net.minecraft.world.World w, int cx, int cz) { return on(w) && !w.isRemote ? nChunkEntry(w.sc_dim, cx, cz) : null; }
    public static long chunkInhabited(net.minecraft.world.World w, int cx, int cz) { return on(w) ? nChunkInhabited(w.sc_dim, w.isRemote, cx, cz) : 0L; }
    static native char[] nChunkBlocks(int dim, boolean remote, int cx, int cz);
    /** the engine's chunk (cx, cz) block for block, as legacy ids (id << 4 | meta) section after section, each indexed
     *  (y << 8) | (z << 4) | x; null when the chunk is not there (Chunk.getBlockStorageArray: EngineSection) */
    public static char[] chunkBlocks(net.minecraft.world.World w, int cx, int cz) { return on(w) ? nChunkBlocks(w.sc_dim, w.isRemote, cx, cz) : null; }
    /** ExtendedBlockStorage.set on the engine's chunk: the block alone, no light, neighbour or tile entity update */
    public static void setRaw(net.minecraft.world.World w, int x, int y, int z, int legacy) {
        if (on(w)) nWorld(w.sc_dim, w.isRemote, 6, x, y, z, legacy, 0, 0, 0, false);
    }
    static native int[] nClientFlags();
    /** {Locale.isUnicode, Minecraft.isUnicode, debug FPS, ambient occlusion, GUI update counter, LAN open} */
    public static int[] clientFlags() { int[] r = wired ? nClientFlags() : null; return r == null || r.length < 9 ? java.util.Arrays.copyOf(r == null ? new int[0] : r, 9) : r; }
    static native void nIngameFocus(boolean on);
    /** Minecraft.setIngameNotInFocus / setIngameFocus's grab: the engine's mouse let go or grabbed */
    public static void ingameFocus(boolean on) { if (wired) nIngameFocus(on); }
    static native String[] nLanguages();
    /** the game's languages: "code\tname\tregion\tbidirectional" each */
    public static String[] languages() { String[] r = wired ? nLanguages() : null; return r == null ? new String[0] : r; }
    static native int nRunCommand(int dim, int id, double x, double y, double z, String line, boolean feedback);
    static native String[] nCommandNames();
    /** a command line run by the engine's dispatcher as an entity of a server world, or at a position in it */
    public static int runCommand(net.minecraft.world.World w, net.minecraft.entity.Entity sender, double x, double y, double z, String line, boolean feedback) {
        return on(w) && !w.isRemote && line != null ? nRunCommand(w.sc_dim, idOf(sender), x, y, z, line, feedback) : 0;
    }
    /** the engine's commands: "name\talias\talias" each */
    public static String[] commandNames() { String[] r = wired ? nCommandNames() : null; return r == null ? new String[0] : r; }
    static native void nItemPickup(int dim, int item, int player);
    /** EntityItem.onCollideWithPlayer: the engine's pickup of the item by the player */
    public static void itemPickup(net.minecraft.entity.Entity item, net.minecraft.entity.Entity player) {
        if (on(item) && on(player)) nItemPickup(item.world.sc_dim, item.sc_id, player.sc_id);
    }
    /** an entity's keyed string ("item.owner", "custom_name"), and setting one (null clears it) */
    public static String entityString(net.minecraft.entity.Entity e, String key) {
        if (!on(e)) return null;
        String s = SimNative.string(e.world.sc_dim, e.world.isRemote, e.sc_id, key);
        return s == null || s.isEmpty() ? null : s;
    }
    public static void setEntityString(net.minecraft.entity.Entity e, String key, String value) {
        if (on(e) && !e.world.isRemote) SimNative.setString(e.world.sc_dim, e.sc_id, key, value == null ? "" : value);
    }
    static native String[] nSb(int op, boolean remote, String a, String b, int v);
    /** the engine's scoreboard (src/forge/forge_ext.c n_sb): the server's, or the client's copy when remote */
    public static String[] scoreboard(int op, boolean remote, String a, String b, int v) { return wired ? nSb(op, remote, a, b, v) : null; }
    static native String[] nGlStrings();
    /** GL_VENDOR, GL_RENDERER, GL_VERSION, GL_EXTENSIONS of the engine's GL context (slopcraft.forge.client.GLInfo) */
    public static String[] glStrings() { return wired ? nGlStrings() : null; }
    /** Villagers: Forge's villager professions for the engine, and one trade a mod gave a villager */
    static native void nVillagerProfessions(String[] rows);
    static native void nVillagerTrade(int dim, int id, byte[] buy1, byte[] buy2, byte[] sell, int uses, int maxUses, boolean rewardExp);
    static native int nVillageOp(int dim, int id, int op, int entity, long most, long least, int delta);
    static native int[] nJavaEntities();
    static native byte[] nVanillaTile(int dim, int x, int y, int z);
    static native void nVanillaTileSet(int dim, int x, int y, int z, byte[] nbt);
    static native byte[] nContainerSlot(int dim, int x, int y, int z, int slot);
    static native void nContainerSetSlot(int dim, int x, int y, int z, int slot, byte[] stack);
    static native void nContainerFillLoot(int dim, int x, int y, int z);
    static native byte[] nLuaRecipeCraft(int index, byte[][] grid, int w, int h);
    static native int nSoundFile(String ns, String path, int category, float x, float y, float z, float volume, float pitch,
                                 boolean attenuate, boolean loop);
    static native void nSoundStop(int handle);
    static native String nSoundPick(String event);
    static native void nSoundUpdate(int handle, float x, float y, float z, float volume, float pitch);
    static native boolean nSoundPlaying(int handle);
    static native byte[] nItemEntity(int dim, boolean remote, int id);
    static native void nItemEntitySet(int dim, boolean remote, int id, byte[] stack, int delay);

    /** the local player's name (Minecraft.getSession) */
    public static String playerName() { return wired ? nPlayerName() : null; }
    /** the local player's UUID, without dashes, as Session.getPlayerID has it */
    public static String playerUuid() { return wired ? nPlayerUuid() : null; }

    /* ---- key bindings (options.h): KeyBinding, GameSettings */
    public static int keyRegister(String name, String category, int defaultCode) { return wired ? nKeyRegister(name, category, defaultCode) : -1; }
    public static boolean keyDown(int h) { return wired && nKeyDown(h); }
    public static boolean keyConsume(int h) { return wired && nKeyConsume(h); }
    public static int keyCode(int h) { return wired ? nKeyCode(h) : 0; }
    public static void keySetCode(int h, int code) { if (wired) nKeySetCode(h, code); }
    public static String keyDisplayName(int code) { return wired ? nKeyDisplayName(code) : String.valueOf(code); }
    public static int[] options() { return wired ? nOptions() : null; }
    public static String language() { return wired ? nLanguage() : null; }

    /* ---- the game's players and worlds (Events, Peers) */
    public static int[] clientPlayer() { return wired ? nClientPlayer() : null; }
    public static int[] serverDims() { return wired ? nServerDims() : null; }
    static native boolean nOpenDim(int dim);
    /** the server's world of a registered dimension, opened when nobody is in it yet (on the server's thread only) */
    public static boolean openDim(int dim) {
        if (!wired || !Host.logicalServer() || !net.minecraftforge.common.DimensionManager.isDimensionRegistered(dim)) return false;
        for (int d : serverDims() == null ? new int[0] : serverDims()) if (d == dim) return true;
        return nOpenDim(dim);
    }
    public static int[] serverPlayers() { return wired ? nServerPlayers() : null; }
    public static int[] playerByName(String name) { return wired ? nPlayerByName(name) : null; }

    /** SoundHandler.playSound: a sound event by name, at a position or (ui) on the listener */
    public static void playSound(String event, float x, float y, float z, float volume, float pitch, int category, boolean ui) {
        if (wired && event != null) nPlaySound(event, x, y, z, volume, pitch, category, ui);
    }

    /** World.neighborChanged (0), notifyNeighborsOfStateChange (1; pos2 given: observers too), markBlockRangeForRenderUpdate (2),
     *  updateComparatorOutputLevel (3) */
    public static void world(net.minecraft.world.World w, int what, net.minecraft.util.math.BlockPos pos, int block, net.minecraft.util.math.BlockPos pos2) {
        if (!wired || pos == null) return;
        nWorld(w.sc_dim, w.isRemote, what, pos.getX(), pos.getY(), pos.getZ(), block,
               pos2 == null ? 0 : pos2.getX(), pos2 == null ? 0 : pos2.getY(), pos2 == null ? 0 : pos2.getZ(), pos2 != null);
    }

    /** PlayerCapabilities: {creative, flying, allowFlying, invulnerable, allowEdit, flySpeed, walkSpeed} */
    public static float[] abilities(net.minecraft.entity.Entity e) {
        return wired && e.sc_bound && e.world != null ? nAbilities(e.world.sc_dim, e.world.isRemote, e.sc_id) : null;
    }

    /* ---- the world and its entities, for the views (net.minecraft.world.World, Entity and its subclasses) */
    private static boolean on(net.minecraft.world.World w) { return wired && w != null; }
    private static boolean on(net.minecraft.entity.Entity e) { return wired && e != null && e.sc_bound && e.world != null; }
    private static int idOf(net.minecraft.entity.Entity e) { return e != null && e.sc_bound ? e.sc_id : -1; }

    /** the ids of the engine entities whose boxes touch the box, but except's */
    public static int[] entitiesIn(net.minecraft.world.World w, net.minecraft.entity.Entity except, net.minecraft.util.math.AxisAlignedBB bb) {
        if (!on(w) || bb == null) return new int[0];
        return nEntitiesIn(w.sc_dim, w.isRemote, idOf(except), bb.minX, bb.minY, bb.minZ, bb.maxX, bb.maxY, bb.maxZ);
    }

    public static void sound(net.minecraft.world.World w, net.minecraft.entity.Entity except, double x, double y, double z,
                             String name, int category, float volume, float pitch) {
        if (on(w) && name != null) nSound(w.sc_dim, w.isRemote, idOf(except), x, y, z, name, category, volume, pitch);
    }

    public static void event(net.minecraft.world.World w, net.minecraft.entity.Entity except, int type, net.minecraft.util.math.BlockPos pos, int data) {
        if (on(w) && pos != null) nEvent(w.sc_dim, w.isRemote, idOf(except), type, pos.getX(), pos.getY(), pos.getZ(), data);
    }

    public static void particle(net.minecraft.world.World w, int type, double x, double y, double z, double vx, double vy, double vz, int param) {
        if (on(w)) nParticle(w.sc_dim, w.isRemote, type, x, y, z, vx, vy, vz, param);
    }

    /** WorldServer.spawnParticle: one SPacketParticles to each player in reach (player = -1), or to that player */
    public static void serverParticles(net.minecraft.world.World w, int type, boolean longDistance, double x, double y, double z,
                                       int count, double dx, double dy, double dz, double speed, int param, int player) {
        if (on(w) && !w.isRemote) nServerParticles(w.sc_dim, type, longDistance, x, y, z, count, dx, dy, dz, speed, param, player);
    }

    /** a new item entity: the stack, where, its motion and pickup delay; its id, or -1 */
    public static int spawnItem(net.minecraft.world.World w, double x, double y, double z, net.minecraft.item.ItemStack s,
                                double mx, double my, double mz, int delay) {
        if (!on(w) || w.isRemote || s == null || s.isEmpty()) return -1;
        return nSpawnItem(w.sc_dim, false, x, y, z, Bridge.stackToNbt(s), mx, my, mz, delay);
    }

    /** a lightning bolt of the engine's (World.addWeatherEffect); its id, or -1 */
    public static int lightning(net.minecraft.world.World w, double x, double y, double z, boolean effectOnly) {
        return on(w) && !w.isRemote ? nLightning(w.sc_dim, x, y, z, effectOnly) : -1;
    }

    public static int spawnXp(net.minecraft.world.World w, double x, double y, double z, int value) {
        return on(w) && !w.isRemote ? nSpawnXp(w.sc_dim, x, y, z, value) : -1;
    }

    public static void fire(net.minecraft.entity.Entity e, int seconds) { if (on(e)) nFire(e.world.sc_dim, e.world.isRemote, e.sc_id, seconds); }

    /** op 0 add, 1 remove, 2 ask -> {active, amplifier, duration} */
    public static int[] potion(net.minecraft.entity.Entity e, int op, int potion, int duration, int amplifier, boolean ambient, boolean particles) {
        if (!on(e)) return new int[3];
        return nPotion(e.world.sc_dim, e.world.isRemote, e.sc_id, op, potion, duration, amplifier, ambient, particles);
    }

    /** 0 light, 1 sky, 2 block, 3 canSeeSky, 4 height, 5 precipitation height, 6 light from neighbours, 7 sea level,
     *  8 the chunk's non-empty sections (chunkSections) */
    public static int light(net.minecraft.world.World w, int x, int y, int z, int what) {
        return on(w) ? nLight(w.sc_dim, w.isRemote, x, y, z, what) : (what == 4 || what == 5 ? 64 : what == 7 ? 63 : 15);
    }

    /** the sections of the engine's chunk (cx, cz) that hold a block, a bit each (Chunk.isEmptyBetween); 0 for a
     *  chunk that is not loaded (on the server it is loaded or generated, as WorldServer.getChunk does) */
    public static int chunkSections(net.minecraft.world.World w, int cx, int cz) {
        return on(w) ? nLight(w.sc_dim, w.isRemote, cx << 4, 0, cz << 4, 8) : 0;
    }

    public static void setAbilities(net.minecraft.entity.Entity e, int flags) { if (on(e)) nSetAbilities(e.world.sc_dim, e.world.isRemote, e.sc_id, flags); }

    /** op 0 addExhaustion(a), 1 addStats(a, b), 2 ask; -> {food, saturation} */
    public static float[] food(net.minecraft.entity.Entity e, int op, float a, float b) {
        return on(e) ? nFood(e.world.sc_dim, e.world.isRemote, e.sc_id, op, a, b) : new float[] {20.0F, 5.0F};
    }

    /** into the player's inventory as vanilla's add does; what did not fit (-1: nothing happened) */
    public static int give(net.minecraft.entity.Entity e, net.minecraft.item.ItemStack s) {
        if (!on(e) || s == null || s.isEmpty()) return -1;
        return nGive(e.world.sc_dim, e.world.isRemote, e.sc_id, Bridge.stackToNbt(s));
    }

    public static boolean destroy(net.minecraft.world.World w, net.minecraft.util.math.BlockPos pos, boolean drop) {
        return on(w) && pos != null && nDestroy(w.sc_dim, w.isRemote, pos.getX(), pos.getY(), pos.getZ(), drop);
    }

    public static void schedule(net.minecraft.world.World w, net.minecraft.util.math.BlockPos pos, int block, int delay, int priority) {
        if (on(w) && pos != null) nSchedule(w.sc_dim, w.isRemote, pos.getX(), pos.getY(), pos.getZ(), block, delay, priority);
    }

    /** {type (0 miss, 1 block), x, y, z, face, hit x, y, z} */
    public static double[] ray(net.minecraft.world.World w, double x0, double y0, double z0, double x1, double y1, double z1,
                               boolean liquids, boolean ignoreNoBox) {
        return on(w) ? nRay(w.sc_dim, w.isRemote, x0, y0, z0, x1, y1, z1, liquids, ignoreNoBox) : new double[8];
    }

    public static int biome(net.minecraft.world.World w, int x, int z) { return on(w) ? nBiome(w.sc_dim, w.isRemote, x, z) : 1; }

    /** the client world's entities of a mod's own kind: {id, class handle} pairs */
    public static int[] javaEntities() { return wired ? nJavaEntities() : new int[0]; }

    /* ---- a sound file played for a mod that drives paulscode itself */
    public static int soundFile(String ns, String path, int category, float x, float y, float z, float volume, float pitch,
                                boolean attenuate, boolean loop) {
        return wired ? nSoundFile(ns, path, category, x, y, z, volume, pitch, attenuate, loop) : 0;
    }
    /** one of a sound event's sounds: {name, volume, pitch, stream} or null */
    public static String[] soundPick(String event) {
        String s = wired ? nSoundPick(event) : null;
        return s == null ? null : s.split("\\|");
    }
    public static void soundStop(int handle) { if (wired && handle != 0) nSoundStop(handle); }
    static native void nSoundOp(int op, String event, int category, float x, float y, float z, float volume, boolean attenuate);
    static native float nSoundLevel(int category, boolean set, float value);
    /** SoundManager's listeners (the engine's subtitles) told of a sound event the layer played from its file */
    public static void soundNotify(String event, float x, float y, float z, float volume, boolean attenuate) {
        if (wired && event != null) nSoundOp(0, event, 0, x, y, z, volume, attenuate);
    }
    /** 1 stop by event and category ("" any event, -1 any category), 2 stop everything, 3 pause all, 4 resume all */
    public static void soundOp(int op, String event, int category) { if (wired) nSoundOp(op, event == null ? "" : event, category, 0, 0, 0, 0, false); }
    /** the options' level of a SoundCategory (by its ordinal) */
    public static float soundLevel(int category) { return wired ? nSoundLevel(category, false, 0.0F) : 1.0F; }
    public static void setSoundLevel(int category, float value) { if (wired) nSoundLevel(category, true, value); }
    public static void soundUpdate(int handle, float x, float y, float z, float volume, float pitch) {
        if (wired && handle != 0) nSoundUpdate(handle, x, y, z, volume, pitch);
    }
    public static boolean soundPlaying(int handle) { return wired && handle != 0 && nSoundPlaying(handle); }

    public static void xpLevel(net.minecraft.entity.Entity e, int levels) { if (on(e)) nXpLevel(e.world.sc_dim, e.world.isRemote, e.sc_id, levels); }

    /** an engine entity's keyed state ("sheep.color"): read, or set when set is true */
    public static int entityInt(net.minecraft.entity.Entity e, String key, boolean set, int value) {
        return on(e) ? nEntityInt(e.world.sc_dim, e.world.isRemote, e.sc_id, key, set, value) : 0;
    }

    public static String clipboard() { String s = wired ? nClipboard(null) : null; return s == null ? "" : s; }
    public static void setClipboard(String s) { if (wired && s != null) nClipboard(s); }
    /** the server world's village of that id, or (id 0) the nearest one around (x, y, z) within radius - the layout
     *  of src/forge/forge_ext.c village_array - or null */
    public static int[] village(net.minecraft.world.World w, int x, int y, int z, int radius, int id) {
        return on(w) && !w.isRemote ? nVillage(w.sc_dim, x, y, z, radius, id) : null;
    }
    public static int[] villageIds(net.minecraft.world.World w) { return on(w) && !w.isRemote ? nVillageIds(w.sc_dim) : new int[0]; }
    /** a change to (or question about) the engine's village: forge_ext.c n_village_op */
    public static int villageOp(net.minecraft.world.World w, int id, int op, net.minecraft.entity.Entity e, long most, long least, int delta) {
        return on(w) && !w.isRemote ? nVillageOp(w.sc_dim, id, op, idOf(e), most, least, delta) : (op == 4 || op == 5 ? -1 : 0);
    }

    /** the client's tab list: "uuid hex\tname\tgame mode\tping\tdisplay name" each */
    public static String[] playerList() { String[] l = wired ? nPlayerList() : null; return l == null ? new String[0] : l; }

    /** GuiIngame.setOverlayMessage: the line over the hotbar (the action bar), for 60 ticks */
    public static void overlayMessage(String s, boolean animate) { if (wired) nOverlayMessage(s == null ? "" : s, animate); }

    public static int difficulty(net.minecraft.world.World w) { return on(w) ? nDifficulty(w.sc_dim, w.isRemote) : 2; }

    public static void xp(net.minecraft.entity.Entity e, int amount) { if (on(e)) nXp(e.world.sc_dim, e.world.isRemote, e.sc_id, amount); }

    public static String gameRule(int dim, boolean remote, String name) { return wired && name != null ? nGameRule(dim, remote, name) : null; }
    /** a rule a mod adds to (or sets in) a server World's rules: the overworld's level.dat's (type: ValueType's ordinal) */
    public static void gameRuleSet(int dim, String name, String value, int type) {
        if (wired && name != null && value != null) SimNative.gameRuleSet(dim, name, value, type);
    }

    public static net.minecraft.item.ItemStack itemEntity(net.minecraft.entity.Entity e) {
        return on(e) ? Bridge.stackFromNbt(nItemEntity(e.world.sc_dim, e.world.isRemote, e.sc_id)) : net.minecraft.item.ItemStack.EMPTY;
    }

    /** stack null: kept; delay below -1: kept */
    public static void itemEntitySet(net.minecraft.entity.Entity e, net.minecraft.item.ItemStack s, int delay) {
        if (on(e)) nItemEntitySet(e.world.sc_dim, e.world.isRemote, e.sc_id, s == null ? null : Bridge.stackToNbt(s), delay);
    }

    /** {paused, server view distance} */
    private static int[] state() { int[] s = wired ? nState() : null; return s == null ? new int[] {0, 10} : s; }
    public static boolean gamePaused() { return state()[0] != 0; }
    public static int viewDistance() { return state()[1]; }

    /** World's redstone queries (what: 0 strong power, 1 power from a side, 2 powered at all, 3 from the neighbours) */
    public static int redstone(net.minecraft.world.World w, net.minecraft.util.math.BlockPos pos, int what, int facing) {
        return wired && pos != null ? nRedstone(w.sc_dim, w.isRemote, pos.getX(), pos.getY(), pos.getZ(), what, facing) : 0;
    }
    public static String entityKind(int dim, boolean remote, int id) { return wired ? nEntityKind(dim, remote, id) : null; }

    /** the directory a server dimension saves in: the save for the overworld, DIM<n> in it for another */
    public static java.io.File worldDir(int dim) {
        String d = wired ? nWorldDir(dim) : null;
        return d == null || d.isEmpty() ? null : new java.io.File(d);
    }

    public static java.util.UUID entityUuid(net.minecraft.entity.Entity e) {
        long[] u = wired && e.sc_bound ? nEntityUuid(e.world.sc_dim, e.world.isRemote, e.sc_id) : null;
        return u == null ? null : new java.util.UUID(u[0], u[1]);
    }

    public static String entityName(net.minecraft.entity.Entity e) {
        return wired && e.sc_bound ? nEntityName(e.world.sc_dim, e.world.isRemote, e.sc_id) : null;
    }

    /** a chat line (or an action bar message) for a player, as a text component's JSON */
    public static void chat(net.minecraft.entity.Entity player, net.minecraft.util.text.ITextComponent c, boolean actionBar) {
        if (!wired || c == null || !player.sc_bound) return;
        nChat(player.world.sc_dim, player.world.isRemote, player.sc_id, net.minecraft.util.text.ITextComponent.Serializer.componentToJson(c), actionBar);
    }

    public static void explode(net.minecraft.world.World w, net.minecraft.entity.Entity exploder, double x, double y, double z,
                               float size, boolean fire, boolean smoke) {
        if (wired) nExplode(w.sc_dim, w.isRemote, exploder != null && exploder.sc_bound ? exploder.sc_id : -1, x, y, z, size, fire, smoke);
    }

    /** a server player's permission (op) level */
    public static int permLevel(net.minecraft.entity.Entity player) { return wired && player.sc_bound ? nPermLevel(player.sc_id) : 0; }

    /** the GUI's scaled width and height and its scale factor (ScaledResolution) */
    public static int[] scaled() { return wired ? nScaled() : null; }
    static native int[] nMouse();
    static native boolean nVanillaPacket(int eid, int id, byte[] body);
    /** a vanilla packet's protocol id and body, sent to a server player as it is (forge_ext.c n_vanilla_packet) */
    static boolean vanillaPacket(int eid, int id, byte[] body) { return wired && nVanillaPacket(eid, id, body); }
    static native boolean nBlockTaken(int id);
    static native String[] nLuaRegistry();
    static native void nOreAdd(String ore, String item);
    static native String nCommandOwner(String name);
    /** who else has a command of this name: "minecraft", a Lua mod's id, or null */
    static String commandOwner(String name) { return wired ? nCommandOwner(name) : null; }
    /** what the Lua mods registered, one tab separated line each (forge_ext.c n_lua_registry); null without the engine */
    static String[] luaRegistry() { return wired ? nLuaRegistry() : null; }
    /** an entry for the engine's ore dictionary ("mod:name" or "mod:name@meta") */
    static void oreAdd(String ore, String item) { if (wired) nOreAdd(ore, item); }
    /** whether the engine already has a block at this id (a Lua mod's, registered before the Forge layer starts) */
    public static boolean blockTaken(int id) { return wired && nBlockTaken(id); }
    /** {x, y from the bottom, buttons held (a bit each), display width, display height}: LWJGL's Mouse */
    public static int[] mouse() { return wired ? nMouse() : null; }

    /* ---- what used to be constants of the engine's classes (forge_ext.c, "forge stubs sweep") */
    static native int nStat(int dim, boolean remote, int id, String name, int op, int value);
    static native double nAttr(int dim, boolean remote, int id, String name, int op, double value);
    static native String[] nAttrMods(int dim, boolean remote, int id, String name);
    static native boolean nAttrMod(int dim, boolean remote, int id, String name, boolean add, long most, long least,
                                   String modName, double amount, int op, boolean saved);
    static native int[] nPlayerState(int dim, boolean remote, int id);
    static native int nSleep(int dim, boolean remote, int id, int x, int y, int z, int facing);
    static native void nWake(int dim, boolean remote, int id, boolean immediately, boolean setSpawn);
    static native int nRecipes(int dim, int id, String[] names, boolean unlock);
    static native int[] nServerInfo();
    static native String nServerFolder();
    static native boolean nCanSendCommands(String name, long most, long least);
    static native void nUpdatePermission(int eid);
    static native String nWorldInfoString(int dim, boolean remote, String key);

    public static final int STAT_ADD = 0, STAT_SET = 1, STAT_TAKE = 2, STAT_READ = 3;
    /** a server player's statistic (EntityPlayerMP.addStat / takeStat, StatisticsManagerServer): op STAT_*; the value
     *  it has afterwards. A client's player has none of its own (its file is the one SPacketStatistics fills). */
    public static int stat(net.minecraft.entity.Entity player, String name, int op, int value) {
        return on(player) && !player.world.isRemote && name != null ? nStat(player.world.sc_dim, false, player.sc_id, name, op, value) : 0;
    }

    public static final int ATTR_REGISTERED = 0, ATTR_BASE = 1, ATTR_SET_BASE = 2, ATTR_VALUE = 3;
    /** the engine's instance of a vanilla attribute (by its name) of a bound living thing: NaN where the engine has
     *  none, which the Java instance then answers itself (a mod's own attribute, an entity not bound yet) */
    public static double attribute(net.minecraft.entity.Entity e, String name, int op, double value) {
        return on(e) && name != null ? nAttr(e.world.sc_dim, e.world.isRemote, e.sc_id, name, op, value) : Double.NaN;
    }
    /** its modifiers, own and the equipment's: "most least amount-bits operation saved name" each */
    public static String[] attributeModifiers(net.minecraft.entity.Entity e, String name) {
        return on(e) && name != null ? nAttrMods(e.world.sc_dim, e.world.isRemote, e.sc_id, name) : null;
    }
    public static boolean attributeModifier(net.minecraft.entity.Entity e, String name, boolean add, java.util.UUID id,
                                            String modName, double amount, int op, boolean saved) {
        return on(e) && name != null && id != null && nAttrMod(e.world.sc_dim, e.world.isRemote, e.sc_id, name, add,
            id.getMostSignificantBits(), id.getLeastSignificantBits(), modName == null ? "" : modName, amount, op, saved);
    }

    /** the engine player's {main hand (1 right), sleeping, sleep timer, bed x, y, z, a bed known, spawn set, spawn x, y,
     *  z, forced, ticks elytra flying, score}; null when it is not bound */
    public static int[] playerState(net.minecraft.entity.Entity player) {
        return on(player) ? nPlayerState(player.world.sc_dim, player.world.isRemote, player.sc_id) : null;
    }
    /** EntityPlayer.trySleep past Forge's event: the SleepResult's ordinal (4, OTHER_PROBLEM, unbound) */
    public static int sleep(net.minecraft.entity.Entity player, int x, int y, int z, int facing) {
        return on(player) ? nSleep(player.world.sc_dim, player.world.isRemote, player.sc_id, x, y, z, facing) : 4;
    }
    public static void wake(net.minecraft.entity.Entity player, boolean immediately, boolean setSpawn) {
        if (on(player)) nWake(player.world.sc_dim, player.world.isRemote, player.sc_id, immediately, setSpawn);
    }
    /** a server player's recipe book: the recipes (registry names) unlocked or locked */
    public static int recipes(net.minecraft.entity.Entity player, String[] names, boolean unlock) {
        return on(player) && !player.world.isRemote && names != null ? nRecipes(player.world.sc_dim, player.sc_id, names, unlock) : 0;
    }
    /** {running, dedicated, pvp, allow nether, online mode, max players, spawn protection, demo, allow flight,
     *  commands allowed for all, op permission level}; null without the engine */
    public static int[] serverInfo() { return wired ? nServerInfo() : null; }
    public static String serverFolder() { return wired ? nServerFolder() : null; }
    public static boolean canSendCommands(com.mojang.authlib.GameProfile profile) {
        if (!wired || profile == null) return false;
        java.util.UUID u = profile.getId() != null ? profile.getId() : net.minecraft.entity.player.EntityPlayer.getOfflineUUID(profile.getName());
        return nCanSendCommands(profile.getName(), u.getMostSignificantBits(), u.getLeastSignificantBits());
    }
    public static void updatePermission(net.minecraft.entity.Entity player) { if (wired && player != null && player.sc_bound) nUpdatePermission(player.sc_id); }
    public static String worldInfoString(int dim, boolean remote, String key) { return wired ? nWorldInfoString(dim, remote, key) : null; }

    static native int[] nExplosionBlocks(int dim, boolean remote, int exploder, double x, double y, double z, float size);
    static native int[] nExplosionVictims(int dim, boolean remote, int exploder, double x, double y, double z, float size);
    static native double[] nExplosionHit(int dim, boolean remote, int exploder, double x, double y, double z, float size, int[] ids);
    static native void nExplosionDestroy(int dim, boolean remote, int exploder, double x, double y, double z, float size,
                                         boolean fire, boolean terrain, boolean particles, int[] xyz);
    /** a mod's own Explosion (net.minecraft.world.Explosion): doExplosionA's rays, x y z each */
    public static int[] explosionBlocks(net.minecraft.world.World w, net.minecraft.entity.Entity exploder, double x, double y, double z, float size) {
        return on(w) ? nExplosionBlocks(w.sc_dim, w.isRemote, idOf(exploder), x, y, z, size) : null;
    }
    /** the ids of the entities in its box */
    public static int[] explosionVictims(net.minecraft.world.World w, net.minecraft.entity.Entity exploder, double x, double y, double z, float size) {
        return on(w) ? nExplosionVictims(w.sc_dim, w.isRemote, idOf(exploder), x, y, z, size) : null;
    }
    /** those entities hurt and pushed: {player id, knockback x, y, z} each */
    public static double[] explosionHit(net.minecraft.world.World w, net.minecraft.entity.Entity exploder, double x, double y, double z, float size, int[] ids) {
        return on(w) ? nExplosionHit(w.sc_dim, w.isRemote, idOf(exploder), x, y, z, size, ids) : null;
    }
    /** doExplosionB over the list */
    public static void explosionDestroy(net.minecraft.world.World w, net.minecraft.entity.Entity exploder, double x, double y, double z, float size,
                                        boolean fire, boolean terrain, boolean particles, int[] xyz) {
        if (on(w)) nExplosionDestroy(w.sc_dim, w.isRemote, idOf(exploder), x, y, z, size, fire, terrain, particles, xyz);
    }

    static native String nServerAddress();
    /** the multiplayer server the client is connected to, "host:port"; null in single player */
    public static String serverAddress() { return wired ? nServerAddress() : null; }

    static native byte[] nEntityNbt(int dim, int id);
    static native boolean nEntityNbtSet(int dim, int id, byte[] nbt);
    /** Entity.writeToNBT of an engine entity on the server (no "id"); null when the engine has none for it */
    public static net.minecraft.nbt.NBTTagCompound entityNbt(net.minecraft.entity.Entity e) {
        if (!on(e) || e.world.isRemote) return null;
        byte[] b = nEntityNbt(e.world.sc_dim, e.sc_id);
        return b == null || b.length == 0 ? null : Tiles.nbt(b);
    }
    /** Entity.readFromNBT of an engine entity on the server */
    public static boolean entityNbtSet(net.minecraft.entity.Entity e, net.minecraft.nbt.NBTTagCompound c) {
        return on(e) && !e.world.isRemote && c != null && nEntityNbtSet(e.world.sc_dim, e.sc_id, Tiles.bytes(c));
    }

    static native void nParticleOp(int op, int dim, int x, int y, int z, int a, int b, int c);
    /** the engine's vanilla particle effects on the client's world: 0 a block's destroy effects (a: state id), 1 its
     *  hit effects (a: side), 2 a ParticleEmitter at an entity (a: its id, b: the type's id, c: the lifetime) */
    public static void particleOp(int op, net.minecraft.world.World w, int x, int y, int z, int a, int b, int c) {
        if (on(w) && w.isRemote) nParticleOp(op, w.sc_dim, x, y, z, a, b, c);
    }

    /** IThreadListener.addScheduledTask: the engine calls a mod on the thread its task belongs to (the client's or
     *  the server's), so the task runs now, and the future is already done. */
    public static <V> ListenableFuture<V> runNow(Callable<V> task) {
        ListenableFutureTask<V> t = ListenableFutureTask.create(task);
        t.run();
        return t;
    }
}
