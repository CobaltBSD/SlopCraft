/* Forge 1.12.2's FMLCommonHandler, for the build against the real libraries. SlopCraft runs the client and its
 * integrated server in one process: getSide() is CLIENT, and getEffectiveSide() is SERVER while server-side logic
 * runs on the calling thread (Host.logicalServer(), set around the engine's server-side callbacks, and SERVER on the
 * integrated server's own thread) and CLIENT otherwise. */
package net.minecraftforge.fml.common;

import net.minecraft.server.MinecraftServer;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.eventhandler.EventBus;
import net.minecraftforge.fml.relauncher.Side;

public class FMLCommonHandler {
    private static final FMLCommonHandler INSTANCE = new FMLCommonHandler();
    public static FMLCommonHandler instance() { return INSTANCE; }
    public Side getSide() { return Side.CLIENT; }
    public Side getEffectiveSide() { return slopcraft.forge.Host.logicalServer() ? Side.SERVER : Side.CLIENT; }
    public EventBus bus() { return MinecraftForge.EVENT_BUS; }
    public MinecraftServer getMinecraftServerInstance() { return slopcraft.forge.Peers.server(); }
    public boolean shouldServerBeKilledQuietly() { return false; }
    /** Forge's CompoundDataFixer, over a vanilla DataFixer of the 1.12.2 data version: a mod registers its own fixers
     *  on it (ModFixs); the engine converts vanilla's data itself, so what it holds is only ever the mods' */
    private net.minecraftforge.common.util.CompoundDataFixer sc_dataFixer;
    public synchronized net.minecraftforge.common.util.CompoundDataFixer getDataFixer() {
        if (sc_dataFixer == null) sc_dataFixer = new net.minecraftforge.common.util.CompoundDataFixer(new net.minecraft.util.datafix.DataFixer(1343));
        return sc_dataFixer;
    }
    public String getModName() { return "fml,forge"; }
    public net.minecraftforge.fml.common.ModContainer findContainerFor(Object mod) {
        return mod instanceof String ? slopcraft.forge.ModLoader.byId((String) mod) : slopcraft.forge.ModLoader.containerFor(mod);
    }
    public void exitJava(int code, boolean hardExit) { slopcraft.forge.Host.log(1, "a mod asked to exit Java (" + code + "); ignored"); }
    public void raiseException(Throwable t, String message, boolean stopGame) { slopcraft.forge.Host.log(1, message); slopcraft.forge.Host.logThrowable(t); }
    public boolean isDisplayCloseRequested() { return false; }
    /** the thread a packet's handler runs its work on: the server for a server-side handler, else the client */
    public net.minecraft.util.IThreadListener getWorldThread(net.minecraft.network.INetHandler handler) {
        if (handler instanceof net.minecraft.network.NetHandlerPlayServer) {
            net.minecraft.server.MinecraftServer s = slopcraft.forge.Peers.server();
            if (s != null) return s;
        }
        return net.minecraft.client.Minecraft.getMinecraft();
    }
    public void firePlayerCraftingEvent(net.minecraft.entity.player.EntityPlayer player, net.minecraft.item.ItemStack crafted, net.minecraft.inventory.IInventory craftMatrix) {
        MinecraftForge.EVENT_BUS.post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.ItemCraftedEvent(player, crafted, craftMatrix));
    }
    public void firePlayerSmeltedEvent(net.minecraft.entity.player.EntityPlayer player, net.minecraft.item.ItemStack smelted) {
        MinecraftForge.EVENT_BUS.post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.ItemSmeltedEvent(player, smelted));
    }
    public void firePlayerChangedDimensionEvent(net.minecraft.entity.player.EntityPlayer player, int fromDim, int toDim) {
        MinecraftForge.EVENT_BUS.post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.PlayerChangedDimensionEvent(player, fromDim, toDim));
    }
    /* Forge's crash report details: what a mod registers is added to every CrashReport made (its constructor asks) */
    private final java.util.List<ICrashCallable> sc_crashCallables = new java.util.concurrent.CopyOnWriteArrayList<>();
    public void registerCrashCallable(ICrashCallable callable) { sc_crashCallables.add(callable); }
    public void enhanceCrashReport(net.minecraft.crash.CrashReport crashReport, net.minecraft.crash.CrashReportCategory category) {
        for (ICrashCallable call : sc_crashCallables) category.addDetail(call.getLabel(), call);
    }
    public org.apache.logging.log4j.Logger getFMLLogger() { return FMLLog.log; }
    /** FMLClientHandler.showGuiScreen: the screen (a GuiScreen, or null to close) */
    public void showGuiScreen(Object clientGuiElement) {
        net.minecraft.client.Minecraft.getMinecraft().displayGuiScreen((net.minecraft.client.gui.GuiScreen) clientGuiElement);
    }

    public void firePlayerLoggedIn(net.minecraft.entity.player.EntityPlayer player) { MinecraftForge.EVENT_BUS.post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.PlayerLoggedInEvent(player)); }
    public void firePlayerLoggedOut(net.minecraft.entity.player.EntityPlayer player) { MinecraftForge.EVENT_BUS.post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.PlayerLoggedOutEvent(player)); }

    /* [fgmisc] */
    /** Forge's: the client's language (FMLClientHandler.getCurrentLanguage) */
    public String getCurrentLanguage() { return net.minecraftforge.fml.client.FMLClientHandler.instance().getCurrentLanguage(); }
    /** Forge's: the client's saves folder */
    public java.io.File getSavesDirectory() { return net.minecraftforge.fml.client.FMLClientHandler.instance().getSavesDirectory(); }
    /** Forge's: PlayerEvent.ItemPickupEvent, for a pickup a mod makes itself (Avaritia's collation item) */
    public void firePlayerItemPickupEvent(net.minecraft.entity.player.EntityPlayer player, net.minecraft.entity.item.EntityItem item, net.minecraft.item.ItemStack clone) {
        bus().post(new net.minecraftforge.fml.common.gameevent.PlayerEvent.ItemPickupEvent(player, item, clone));
    }
    /** Forge's: the task run now, on this thread, and waited for */
    public static void callFuture(java.util.concurrent.FutureTask<?> task) {
        try {
            task.run();
            task.get();
        } catch (InterruptedException | java.util.concurrent.ExecutionException e) {
            FMLLog.log.fatal("Exception caught executing FutureTask: {}", e.toString(), e);
        }
    }
    /** Forge's: the lines its main menu shows at the bottom left (computeBranding) */
    private java.util.List<String> sc_brandings, sc_brandingsNoMC;
    public synchronized java.util.List<String> getBrandings(boolean includeMC) {
        if (sc_brandings == null) {
            com.google.common.collect.ImmutableList.Builder<String> brd = com.google.common.collect.ImmutableList.builder();
            net.minecraftforge.fml.common.Loader l = net.minecraftforge.fml.common.Loader.instance();
            brd.add(l.getMCVersionString());
            brd.add(l.getMCPVersionString());
            brd.add("Powered by Forge " + net.minecraftforge.common.ForgeVersion.getVersion());
            brd.addAll(net.minecraftforge.fml.client.FMLClientHandler.instance().getAdditionalBrandingInformation());
            int tModCount = l.getModList().size();
            int aModCount = l.getActiveModList().size();
            brd.add(String.format("%d mod%s loaded, %d mod%s active", tModCount, tModCount != 1 ? "s" : "", aModCount, aModCount != 1 ? "s" : ""));
            sc_brandings = brd.build();
            sc_brandingsNoMC = sc_brandings.subList(1, sc_brandings.size());
        }
        return includeMC ? sc_brandings : sc_brandingsNoMC;
    }
    /** Forge's: a .lang file that says PARSE_ESCAPES on its first line is read as a properties file into table (and
     *  null returned); any other comes back to be read as vanilla reads it */
    public java.io.InputStream loadLanguage(java.util.Map<String, String> table, java.io.InputStream inputstream) throws java.io.IOException {
        byte[] data = org.apache.commons.io.IOUtils.toByteArray(inputstream);
        boolean isEnhanced = false;
        for (String line : org.apache.commons.io.IOUtils.readLines(new java.io.ByteArrayInputStream(data), java.nio.charset.StandardCharsets.UTF_8)) {
            if (!line.isEmpty()) {
                isEnhanced = line.contains("PARSE_ESCAPES");
                break;
            }
        }
        if (!isEnhanced) return new java.io.ByteArrayInputStream(data);
        java.util.Properties props = new java.util.Properties();
        props.load(new java.io.InputStreamReader(new java.io.ByteArrayInputStream(data), java.nio.charset.StandardCharsets.UTF_8));
        for (java.util.Map.Entry<Object, Object> e : props.entrySet()) table.put((String) e.getKey(), (String) e.getValue());
        props.clear();
        return null;
    }
}
