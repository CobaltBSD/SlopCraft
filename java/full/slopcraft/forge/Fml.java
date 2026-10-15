/* Fml - the natives of FML's plumbing (src/forge/forge_fml.inc), for the classes that stand for Forge's and vanilla's
 * own (GameSettings, the LWJGL input queues, the handshake, the missing mappings). [fgmisc] */
package slopcraft.forge;

public final class Fml {
    private Fml() {}

    /* ---- GameSettings: the engine's options (options.h) by options.txt key, and the options screens' calls ---- */
    /** saveOptions' text of the engine's options, and the "sc." lines of the fields options.txt does not hold */
    public static native String optionsText();
    /** one options.txt line (or an "sc." one) applied to the engine's options, as loadOptions applies it */
    public static native void optionSet(String key, String value);
    /** by GameSettings.Options ordinal: what 0 getOptionFloatValue, 1 getOptionOrdinalValue (1 / 0), 2
     *  setOptionFloatValue(value), 3 setOptionValue((int) value) */
    public static native float optionCall(int what, int option, float value);
    /** getKeyBinding: the option's button text */
    public static native String optionLabel(int option);
    /** saveOptions (options.txt, then the client's settings to the server) */
    public static native void optionsSave();
    /** loadOptions: options.txt read again */
    public static native void optionsLoad();
    /** sendSettingsToServer */
    public static native void optionsSend();

    /* ---- LWJGL's Mouse: the engine's pointer ---- */
    /** setCursorPosition, in LWJGL's window pixels (from the bottom left) */
    public static native void mouseSet(int x, int y);
    /** setGrabbed: the engine's platform takes or lets go of the pointer */
    public static native void mouseGrab(boolean grab);
    /** isGrabbed: the game has the pointer (in-game focus) */
    public static native boolean mouseGrabbed();

    /* ---- Minecraft's own: the game object is the engine (game.c) */
    /** setRenderViewEntity: 0 the player */
    public static native void viewEntity(int id);
    /** getRenderViewEntity: the id of the entity the camera looks from (the player's when it looks from the player) */
    public static native int viewEntityId();
    public static native void shutdown();
    public static native void resize(int width, int height);
    public static native int maxTextureSize();
    public static native float tickLength();
    public static native boolean reducedDebug();
    /** launchIntegratedServer: settings null, or "seed, game type, hardcore, commands, structures, bonus chest,
     *  generator, its options", tab separated */
    public static native void launchWorld(String folder, String name, String settings);

    /* ---- EntityRenderer's post-processing shader (render_post.c) */
    /** loadShader: true when the group loaded */
    public static native boolean shaderLoad(String location);
    public static native boolean shaderActive();
    public static native void shaderStop();
    /** the loaded group's location ("ns:shaders/post/x.json"), null with none */
    public static native String shaderName();

    /* ---- the client's player */
    /** ItemRenderer: op 0 resetEquippedProgress(hand), 1 updateEquippedItem */
    public static native void equip(int op, int hand);
    /** PlayerControllerMP.processRightClickBlock with the client's player: 1 SUCCESS, 0 PASS, -1 FAIL */
    public static native int useOnBlock(int hand, int x, int y, int z, int face, float hx, float hy, float hz);
    /** GuiScreenAdvancements.setSelectedTab: the tab of that root advancement */
    public static native void advancementTab(String id);

    /* ---- the server's (server_chunks.c, server_track.c, mobs_misc.c) */
    /** PlayerChunkMap / PlayerChunkMapEntry: op 0 entry addPlayer, 1 entry removePlayer, 2 removeEntry, 3 map addPlayer,
     *  4 map removePlayer; player by entity id */
    public static native void chunkMap(int op, int dim, int cx, int cz, int player);
    /** EntityTracker / EntityTrackerEntry: op 0 the tracked entities' ids (int[]), 1 the players tracking entity e,
     *  2 isVisibleTo(player), 3 updatePlayerEntity(player), 4 the player leaves the entity's set without being told,
     *  5 sendLeashedEntitiesInChunk(player, chunk e = cx, player = cz) */
    public static native int[] tracker(int op, int dim, int e, int player);
    /** EntityXPOrb.onCollideWithPlayer on the server */
    public static native void xpPickup(int dim, int orb, int player);
    /** ChunkProviderServer.getLoadedChunkCount */
    public static native int loadedChunks(int dim);

    /** GuiWinGame.onFinished of the credits a mod showed: run when the engine's screen ends (gui_credits.c) */
    public static volatile Runnable sc_winFinished;
    static void winFinished() {
        Runnable r = sc_winFinished;
        sc_winFinished = null;
        if (r == null) return;
        try { r.run(); } catch (Throwable t) { Host.log(1, "forge: GuiWinGame's onFinished failed: " + t); }
    }
    /** EntityTracker.sendLeashedEntitiesInChunk: what stands in the chunk sent to the player, and its leads */
    public static native void leashedInChunk(int dim, int player, int cx, int cz);
    /** ChunkProviderClient.unloadChunk: the client's copy of the chunk let go */
    public static native void unloadClientChunk(int dim, int cx, int cz);
    /** the engine's model of the item (model.h models_get_item): a 3D one in a screen (RenderItem.shouldRenderItemIn3D) */
    public static native boolean itemGui3d(int item, int damage);
}
