/* Guis - a mod's screens, as FML runs them, on the engine's windows.
 *
 * SERVER. EntityPlayer.openGui on the logical server asks the mod's IGuiHandler for its Container
 * (getServerGuiElement) and the engine opens a window for it (src/server_window.c, GUI_FORGE): the Container's own
 * slots become the window's, in the Container's order (which is the protocol's), the mod's slots mirroring the
 * inventories they are slots of and the player's slots being the engine player's inventory itself. The client is
 * told with FML's own OpenGui message (channel "FML", discriminator 1: window id, mod id, gui id, x, y, z), as
 * Forge's server does. Clicks are the engine's container logic (the port of Container.slotClick that every vanilla
 * window uses) over the mirror, asking the mod's Slot.isItemValid and getItemStackLimit; after each click the
 * mirror is written into the mod's slots (Slot.putStack), and every tick the Container's detectAndSendChanges runs
 * - where a machine does its work - and the mirror is read back, so what the mod's code changes reaches the
 * player too. canInteractWith is asked every tick and closes the window, onContainerClosed runs when it closes.
 *
 * CLIENT. The OpenGui message asks the mod's handler for its client element (getClientGuiElement), a GuiContainer
 * whose Container gives the slot positions, and the engine shows a container screen with those slots: the engine
 * draws and clicks the slots, the mod's GuiContainer draws its background and foreground layers and its buttons
 * through the recorded drawing calls (GuiOps), and gets the clicks that miss the slots. Minecraft.displayGuiScreen
 * of any other GuiScreen (a client-only screen, openGui on the client) shows it the same way, drawScreen and all.
 *
 * Everything a mod's code throws here is caught, logged with the mod, and ends in the screen being closed. */
package slopcraft.forge;

import java.util.HashMap;
import java.util.List;
import java.util.Map;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiScreen;
import net.minecraft.client.gui.inventory.GuiContainer;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.entity.player.InventoryPlayer;
import net.minecraft.inventory.Container;
import net.minecraft.inventory.Slot;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.nbt.NBTTagList;
import net.minecraft.world.World;
import net.minecraftforge.fml.common.ModContainer;
import net.minecraftforge.fml.common.network.NetworkRegistry;

public final class Guis {
    private Guis() {}

    /* ================================================================== server */

    private static final class Window {
        Container container;
        EntityPlayer player;
        String mod;
        Slot[] own;                     // the mod's own slots, by the ordinal the engine's mirror uses
        ItemStack[] mirror;             // what the engine's mirror held when it last read or wrote the slots
    }

    private static final Map<Integer, Window> WINDOWS = new java.util.concurrent.ConcurrentHashMap<>();
    private static final java.util.concurrent.atomic.AtomicInteger HANDLES = new java.util.concurrent.atomic.AtomicInteger(1);

    public static void open(EntityPlayer player, Object mod, int id, World world, int x, int y, int z) {
        ModContainer mc = ModLoader.containerFor(mod);
        if (mc == null) { Host.log(1, "forge: openGui for an unknown mod " + mod); return; }
        if (world == null) world = player.world;
        if (world.isRemote) {
            // FMLNetworkHandler.openGui on the client: a screen with no server half
            Object gui;
            try { gui = NetworkRegistry.INSTANCE.getLocalGuiContainer(mc, player, id, world, x, y, z); }
            catch (Throwable t) { Host.fail(mc.getModId(), "opening screen " + id, t); return; }
            if (gui instanceof GuiScreen) display((GuiScreen) gui);
            return;
        }
        Object server;
        try { server = NetworkRegistry.INSTANCE.getRemoteGuiContainer(mc, player, id, world, x, y, z); }
        catch (Throwable t) { Host.fail(mc.getModId(), "opening container " + id, t); return; }
        if (!(server instanceof Container)) return;       // FML: no container, no window
        Container c = (Container) server;
        int[] layout = new int[c.inventorySlots.size()];
        int handle = register(player, c, mc.getModId(), layout);
        int wid = NativeBridge.openWindow(world.sc_dim, player.sc_id, handle, mc.getModId(), id, x, y, z, layout);
        if (wid < 0) { WINDOWS.remove(handle); return; }
        c.windowId = wid;
        player.openContainer = c;
    }

    /** a Container as a window the engine runs: its handle; layout gets the slots' codes */
    private static int register(EntityPlayer player, Container c, String mod, int[] layout) {
        List<Slot> slots = c.inventorySlots;
        Slot[] own = new Slot[slots.size()];
        int n = 0;
        for (int i = 0; i < slots.size(); i++) {
            Slot s = slots.get(i);
            if (s.inventory instanceof InventoryPlayer && s.getSlotIndex() >= 0 && s.getSlotIndex() < 41) layout[i] = -1 - s.getSlotIndex();
            else { layout[i] = n; own[n++] = s; }
        }
        Window w = new Window();
        w.container = c;
        w.player = player;
        w.mod = mod;
        w.own = java.util.Arrays.copyOf(own, n);
        int handle = HANDLES.getAndIncrement();
        WINDOWS.put(handle, w);
        return handle;
    }

    /* ---- vanilla's own way, which many mods use instead of openGui: EntityPlayerMP.getNextWindowId, the mod's
     * packet to its client, player.openContainer = container, container.addListener(player) - which calls
     * sendAllContents, where the engine's window for the container is made (EntityPlayerMP) */

    public static int nextWindowId(EntityPlayer p) {
        return p.world == null || p.world.isRemote ? 1 : NativeBridge.nextWindowId(p.world.sc_dim, p.sc_id);
    }

    public static void attach(EntityPlayer player, Container c) {
        if (player.world == null || player.world.isRemote || c == null || c.inventorySlots.isEmpty()) return;
        for (Window w : WINDOWS.values()) if (w.container == c) return;
        int[] layout = new int[c.inventorySlots.size()];
        String mod = modOf(c);
        int handle = register(player, c, mod, layout);
        int wid = NativeBridge.attachWindow(player.world.sc_dim, player.sc_id, handle, c.windowId, layout);
        if (wid < 0) { WINDOWS.remove(handle); return; }
        c.windowId = wid;
    }

    /** closeScreen (send = the close packet too) / closeContainer: the engine's window for c, if it has one */
    public static boolean close(EntityPlayer player, Container c, boolean send) {
        if (player.world == null || player.world.isRemote) return false;
        for (Window w : WINDOWS.values())
            if (w.container == c && w.player == player) { NativeBridge.closeWindow(player.world.sc_dim, player.sc_id, send); return true; }
        return false;
    }

    public static void property(EntityPlayer player, Container c, int prop, int value) {
        if (player.world != null && !player.world.isRemote && c != null)
            NativeBridge.windowProperty(player.world.sc_dim, player.sc_id, c.windowId, prop, value);
    }

    private static String modOf(Object o) {
        String n = o.getClass().getName();
        for (ModContainer mc : ModLoader.containers())
            if (mc.getSource() != null && o.getClass().getProtectionDomain() != null
                && o.getClass().getProtectionDomain().getCodeSource() != null
                && o.getClass().getProtectionDomain().getCodeSource().getLocation() != null
                && o.getClass().getProtectionDomain().getCodeSource().getLocation().toString().contains(mc.getSource().getName()))
                return mc.getModId();
        return n;
    }

    /** the engine's mirror of the mod's slots, as {Items: [{Slot: ordinal, id, Count, Damage, tag}]}; tick = 1 runs
     *  the Container's detectAndSendChanges first, as vanilla does every tick */
    public static byte[] windowRead(int handle, boolean tick) {
        Window w = WINDOWS.get(handle);
        if (w == null) return new byte[0];
        try {
            if (tick) w.container.detectAndSendChanges();
            NBTTagList items = new NBTTagList();
            if (w.mirror == null) w.mirror = new ItemStack[w.own.length];
            for (int k = 0; k < w.own.length; k++) {
                ItemStack s = w.own[k].getStack();
                w.mirror[k] = s == null ? ItemStack.EMPTY : s.copy();
                if (s == null || s.isEmpty()) continue;
                NBTTagCompound c = s.writeToNBT(new NBTTagCompound());
                c.setInteger("Slot", k);
                items.appendTag(c);
            }
            NBTTagCompound root = new NBTTagCompound();
            root.setTag("Items", items);
            java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
            net.minecraft.nbt.CompressedStreamTools.write(root, new java.io.DataOutputStream(bo));
            return bo.toByteArray();
        } catch (Throwable t) {
            Host.fail(w.mod, "reading its container", t);
            return new byte[0];
        }
    }

    /** the mirror after a click, written into the mod's slots where it differs */
    public static void windowWrite(int handle, byte[] nbt) {
        Window w = WINDOWS.get(handle);
        if (w == null || nbt == null || nbt.length == 0) return;
        try {
            NBTTagCompound root = net.minecraft.nbt.CompressedStreamTools.read(new java.io.DataInputStream(new java.io.ByteArrayInputStream(nbt)));
            ItemStack[] now = new ItemStack[w.own.length];
            java.util.Arrays.fill(now, ItemStack.EMPTY);
            NBTTagList items = root.getTagList("Items", 10);
            for (int i = 0; i < items.tagCount(); i++) {
                NBTTagCompound c = items.getCompoundTagAt(i);
                int k = c.getInteger("Slot");
                if (k >= 0 && k < now.length) now[k] = new ItemStack(c);
            }
            // only the slots the click changed: putting a stack in one slot may make the mod's code fill others
            // (an uncrafting table's grid from its input), which the engine's mirror cannot know of yet and must not
            // undo; the next read brings them to it
            for (int k = 0; k < w.own.length; k++) {
                ItemStack was = w.mirror != null && w.mirror[k] != null ? w.mirror[k] : w.own[k].getStack();
                if (!ItemStack.areItemStacksEqual(was, now[k]) && !ItemStack.areItemStacksEqual(w.own[k].getStack(), now[k]))
                    w.own[k].putStack(now[k]);
            }
            if (w.mirror == null) w.mirror = new ItemStack[w.own.length];
            for (int k = 0; k < w.own.length; k++) w.mirror[k] = now[k].copy();
        } catch (Throwable t) {
            Host.fail(w.mod, "writing its container", t);
        }
    }

    private static final Map<Class<?>, Boolean> OWN_CLICK = new java.util.concurrent.ConcurrentHashMap<>();

    /** whether a Container class overrides slotClick (Twilight Forest's uncrafting table: its grids, its costs) */
    private static boolean ownClick(Class<?> c) {
        return OWN_CLICK.computeIfAbsent(c, k -> {
            for (Class<?> x = k; x != null && x != Container.class; x = x.getSuperclass())
                for (java.lang.reflect.Method m : x.getDeclaredMethods())
                    if ((m.getName().equals("func_184996_a") || m.getName().equals("slotClick")) && m.getParameterCount() == 4) return true;
            return false;
        });
    }

    /** NetHandlerPlayServer.processClickWindow's openContainer.slotClick, for a Container that overrides it: run as
     *  the mod's code, with the engine's cursor stack as the player's; {result, cursor after} as NBT, or null when
     *  the engine's own port of slotClick is the Container's (it does not override it) */
    public static byte[][] windowClick(int handle, int slot, int button, int mode, byte[] cursor) {
        Window w = WINDOWS.get(handle);
        if (w == null || !ownClick(w.container.getClass())) return null;
        net.minecraft.inventory.ClickType[] types = net.minecraft.inventory.ClickType.values();
        if (mode < 0 || mode >= types.length) return null;
        InventoryPlayer inv = w.player.inventory;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        ItemStack got = ItemStack.EMPTY;
        try {
            inv.setItemStack(Bridge.stackFromNbt(cursor));
            got = w.container.slotClick(slot, button, types[mode], w.player);
            if (got == null) got = ItemStack.EMPTY;
        } catch (Throwable t) {
            Host.fail(w.mod, "Container.slotClick", t);
        }
        ItemStack after = inv.getItemStack();
        inv.setItemStack(ItemStack.EMPTY);
        try { inv.sc_flush(); w.player.sc_push(); }
        catch (Throwable t) { Host.fail(w.mod, "writing back a click", t); }
        finally { Host.setLogicalServer(saved); }
        return new byte[][] {Bridge.stackToNbt(got.copy()), Bridge.stackToNbt(after)};
    }

    public static boolean windowValid(int handle, int ordinal, byte[] stack) {
        Window w = WINDOWS.get(handle);
        if (w == null || ordinal < 0 || ordinal >= w.own.length) return true;
        try {
            ItemStack s = Bridge.stackFromNbt(stack);
            // a stack Java has no item for would be written into the mod's slot as nothing, and so be lost
            if (s.isEmpty() && stack != null && stack.length > 0) return false;
            return w.own[ordinal].isItemValid(s);
        }
        catch (Throwable t) { Host.fail(w.mod, "Slot.isItemValid", t); return false; }
    }

    public static int windowLimit(int handle, int ordinal, byte[] stack) {
        Window w = WINDOWS.get(handle);
        if (w == null || ordinal < 0 || ordinal >= w.own.length) return 64;
        try {
            ItemStack s = Bridge.stackFromNbt(stack);
            return s.isEmpty() ? w.own[ordinal].getSlotStackLimit() : w.own[ordinal].getItemStackLimit(s);
        } catch (Throwable t) { Host.fail(w.mod, "Slot.getItemStackLimit", t); return 64; }
    }

    /** Slot.canTakeStack(player) of the mod's own slot (vanilla's slotClick asks it before a stack leaves) */
    public static boolean windowCanTake(int handle, int ordinal) {
        Window w = WINDOWS.get(handle);
        if (w == null || ordinal < 0 || ordinal >= w.own.length) return true;
        try { return w.own[ordinal].canTakeStack(w.player); }
        catch (Throwable t) { Host.fail(w.mod, "Slot.canTakeStack", t); return false; }
    }

    public static boolean windowCanInteract(int handle) {
        Window w = WINDOWS.get(handle);
        if (w == null) return false;
        try { return w.container.canInteractWith(w.player); }
        catch (Throwable t) { Host.fail(w.mod, "Container.canInteractWith", t); return false; }
    }

    public static void windowClosed(int handle) {
        Window w = WINDOWS.remove(handle);
        if (w == null) return;
        try { w.container.onContainerClosed(w.player); }
        catch (Throwable t) { Host.fail(w.mod, "Container.onContainerClosed", t); }
        if (w.player.openContainer == w.container) w.player.openContainer = w.player.inventoryContainer;
    }

    /* ================================================================== client */

    private static final Map<Integer, GuiScreen> SCREENS = new java.util.concurrent.ConcurrentHashMap<>();
    private static int shown;                          // the handle the engine is showing, 0 none
    private static int screenW = 320, screenH = 240;

    private static Minecraft mc(int dim, int playerId) {
        Minecraft mc = Minecraft.getMinecraft();
        World w = Peers.world(dim, true);
        EntityPlayer p = Peers.player(w, playerId);
        if (w instanceof net.minecraft.client.multiplayer.WorldClient) mc.world = (net.minecraft.client.multiplayer.WorldClient) w;
        if (p instanceof net.minecraft.client.entity.EntityPlayerSP) mc.player = (net.minecraft.client.entity.EntityPlayerSP) p;
        return mc;
    }

    /** FML's OpenGui arrived: the mod's client element, after GuiOpenEvent. {handle, isContainer, xSize, ySize, n,
     *  (code, x, y) * n}, code as openWindow's layout; isContainer 2 is vanilla's crafting table screen, 3 a vanilla
     *  screen a GuiOpenEvent handler swapped in (already shown by the engine); null when the mod has none or a
     *  handler cancelled the screen or asked for none. */
    public static int[] clientOpen(int windowId, String modId, int guiId, int x, int y, int z, int dim, int playerId,
                                   int width, int height) {
        ModContainer mc = ModLoader.byId(modId);
        if (mc == null) { Host.log(1, "forge: the server opened a screen of " + modId + ", which is not loaded here"); return null; }
        screenW = width;
        screenH = height;
        Minecraft m = mc(dim, playerId);
        Object gui;
        try { gui = NetworkRegistry.INSTANCE.getLocalGuiContainer(mc, m.player, guiId, m.world, x, y, z); }
        catch (Throwable t) { Host.fail(modId, "opening screen " + guiId, t); return null; }
        if (!(gui instanceof GuiScreen)) return null;
        // OpenGuiHandler.process -> EntityPlayer.openGui -> FMLNetworkHandler.openGui -> FMLClientHandler.showGuiScreen
        // -> Minecraft.displayGuiScreen, which posts GuiOpenEvent first: a handler may cancel it, ask for no screen,
        // or put a screen of its own up in place of the mod's (which then gets the window id, as OpenGuiHandler sets
        // player.openContainer.windowId after the screen's initGui made its container the open one)
        net.minecraftforge.client.event.GuiOpenEvent ev = new net.minecraftforge.client.event.GuiOpenEvent((GuiScreen) gui);
        boolean cancelled = false;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        try { cancelled = net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(ev); }
        catch (Throwable t) { Host.log(1, "forge: a GuiOpenEvent handler failed: " + t); }
        finally { Host.setLogicalServer(saved); }
        if (cancelled || ev.getGui() == null) return null;
        GuiScreen s = ev.getGui();
        // a handler's screen that is one of vanilla's own is the engine's (as Minecraft.displayGuiScreen shows it):
        // the engine has put it up already, so the C side shows nothing more
        if (s != gui && openEngineScreen(s)) return new int[] {0, 3, 0, 0, 0};
        // vanilla's own crafting table screen over the mod's ContainerWorkbench: the engine's crafting table screen of
        // the window, as a vanilla client shows SPacketOpenWindow's "minecraft:crafting_table" [fgmisc]
        if (s.getClass() == net.minecraft.client.gui.inventory.GuiCrafting.class) return new int[] {0, 2, 0, 0, 0};
        int handle = HANDLES.getAndIncrement();
        SCREENS.put(handle, s);
        try { s.setWorldAndResolution(m, width, height); }
        catch (Throwable t) { Host.fail(modId, "initGui", t); SCREENS.remove(handle); return null; }
        if (s instanceof GuiContainer) {
            GuiContainer g = (GuiContainer) s;
            if (g.inventorySlots != null) g.inventorySlots.windowId = windowId;
            m.currentScreen = s;
            shown = handle;
            return describe(handle, g);
        }
        m.currentScreen = s;
        shown = handle;
        return new int[] {handle, 0, width, height, 0};
    }

    private static int[] describe(int handle, GuiContainer g) {
        List<Slot> slots = g.inventorySlots == null ? java.util.Collections.emptyList() : g.inventorySlots.inventorySlots;
        int[] out = new int[5 + slots.size() * 3];
        out[0] = handle; out[1] = 1; out[2] = g.getXSize(); out[3] = g.getYSize(); out[4] = slots.size();
        int n = 0;
        for (int i = 0; i < slots.size(); i++) {
            Slot s = slots.get(i);
            boolean player = s.inventory instanceof InventoryPlayer && s.getSlotIndex() >= 0 && s.getSlotIndex() < 41;
            out[5 + i * 3] = player ? -1 - s.getSlotIndex() : n++;
            out[6 + i * 3] = s.xPos;
            out[7 + i * 3] = s.yPos;
        }
        return out;
    }

    /* ---- the engine's own screens, which are vanilla's classes to a mod */
    private static final String[] VANILLA_PACKAGES = {"net.minecraft.client.gui.", "net.minecraft.client.gui.inventory.",
        "net.minecraft.client.gui.advancements.", "net.minecraft.client.gui.achievement.", "net.minecraftforge.fml.client."};

    /** vanilla's class for an engine screen's name (GuiOptions, GuiModList ...), made without its constructor: what a
     *  GuiOpenEvent handler looks at with instanceof; null when vanilla has no such class */
    private static GuiScreen token(String simpleName) {
        for (String p : VANILLA_PACKAGES) {
            try {
                Class<?> c = Class.forName(p + simpleName, false, Guis.class.getClassLoader());
                if (GuiScreen.class.isAssignableFrom(c)) return (GuiScreen) Reflect.allocate(c);
            } catch (ClassNotFoundException ignored) { /* the next package */ }
            catch (Throwable t) { return null; }
        }
        return null;
    }

    /** the engine is about to show one of its screens (game.h g_forge_screen_open_hook), or none: GuiOpenEvent for
     *  it. 0 shows it, 1 means a handler cancelled it or showed a screen of its own, 2 that it asked for none. */
    static int engineScreenOpening(String name) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        try {
            GuiScreen token = name == null ? null : token(name);
            if (name != null && token == null) return 0;
            net.minecraftforge.client.event.GuiOpenEvent ev = new net.minecraftforge.client.event.GuiOpenEvent(token);
            if (net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(ev)) return name == null ? 0 : 1;
            GuiScreen g = ev.getGui();
            if (g == token) return 0;
            if (g == null) return name == null ? 0 : 2;
            if (!openEngineScreen(g)) display(g);
            return 1;
        } catch (Throwable t) {
            Host.log(1, "forge: GuiOpenEvent for " + name + " failed: " + t);
            return 0;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /* ---- a mod's config screen, from the Mods screen (FMLClientHandler.getGuiFactoryFor, GuiModList's Config) */
    private static final Map<String, net.minecraftforge.fml.client.IModGuiFactory> FACTORIES = new HashMap<>();

    /** FMLClientHandler.getGuiFactoryFor */
    public static net.minecraftforge.fml.client.IModGuiFactory guiFactory(String modId) { return factory(modId); }

    /** the mod's @Mod(guiFactory), made and initialised once; null when it names none or it failed */
    private static net.minecraftforge.fml.client.IModGuiFactory factory(String modId) {
        if (FACTORIES.containsKey(modId)) return FACTORIES.get(modId);
        net.minecraftforge.fml.client.IModGuiFactory f = null;
        ModContainer mc = ModLoader.byId(modId);
        String cls = mc == null ? null : mc.getGuiClassName();
        if (cls != null && !cls.isEmpty()) {
            try {
                Object mod = mc.getMod();
                ClassLoader cl = mod != null ? mod.getClass().getClassLoader() : Guis.class.getClassLoader();
                f = (net.minecraftforge.fml.client.IModGuiFactory) Class.forName(cls, true, cl).getDeclaredConstructor().newInstance();
                f.initialize(Minecraft.getMinecraft());
            } catch (Throwable t) {
                Host.log(1, "forge: " + modId + "'s gui factory " + cls + " failed: " + t);
                f = null;
            }
        }
        FACTORIES.put(modId, f);
        return f;
    }

    /** whether the mod has a config screen (open false), or open it over the Mods screen (open true); the screen's
     *  way back is vanilla's GuiModList, which is the engine's (openEngineScreen) */
    static boolean modConfig(String modId, boolean open) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        try {
            net.minecraftforge.fml.client.IModGuiFactory f = factory(modId);
            if (f == null || !f.hasConfigGui()) return false;
            if (!open) return true;
            GuiScreen s = f.createConfigGui(token("GuiModList"));
            if (s == null) return false;
            Minecraft.getMinecraft().displayGuiScreen(s);
            return true;
        } catch (Throwable t) {
            Host.log(1, "forge: " + modId + "'s config screen failed: " + t);
            Host.logThrowable(t);
            return false;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** what the engine's screen of s is opened with: GuiChat's text, the sign GuiEditSign edits, whether GuiWinGame
     *  shows the poem [fgmisc] */
    private static String engineArg(GuiScreen s) {
        if (s instanceof net.minecraft.client.gui.GuiChat) return ((net.minecraft.client.gui.GuiChat) s).sc_defaultText();
        if (s instanceof net.minecraft.client.gui.inventory.GuiEditSign) return ((net.minecraft.client.gui.inventory.GuiEditSign) s).sc_engineArg();
        if (s instanceof net.minecraft.client.gui.GuiWinGame) return ((net.minecraft.client.gui.GuiWinGame) s).sc_poem() ? "1" : "0";
        return null;
    }

    /** a mod asked for one of vanilla's own screens by class (new GuiOptions(...)): the engine's, when it has it */
    public static boolean openEngineScreen(GuiScreen s) {
        Class<?> c = s.getClass();
        String n = c.getName();
        for (String p : VANILLA_PACKAGES)
            if (n.startsWith(p) && n.indexOf('.', p.length()) < 0 && n.indexOf('$') < 0) {
                if (Engine.openEngineScreen(c.getSimpleName(), engineArg(s))) {
                    // GuiWinGame.onFinished: run when the engine's credits end (Fml.winFinished)
                    if (s instanceof net.minecraft.client.gui.GuiWinGame) Fml.sc_winFinished = ((net.minecraft.client.gui.GuiWinGame) s).sc_onFinished();
                    return true;
                }
                // the view of an engine container screen that has closed since (a mod's screen's way back to its
                // parent, the chest gone meanwhile): there is nothing to go back to
                if (s instanceof GuiContainer && ((GuiContainer) s).sc_isEngineView()) { display(null); return true; }
                return false;
            }
        return false;
    }

    /** Minecraft.displayGuiScreen: a mod's own screen, or null to close whatever of the mod's is showing. A
     *  GuiContainer is shown with its Container's slots once its window id is known: a mod sets it right after
     *  displayGuiScreen returns (the packet handler of a mod that opens containers itself), so that one waits for
     *  flushPending - the end of the packet, or the next client tick. */
    public static void display(GuiScreen s) {
        Minecraft m = Minecraft.getMinecraft();
        if (s == null) {
            // a mod's screen, or the engine's own screen that is up (a mod closing the inventory)
            if (shown != 0 || (m.currentScreen != null && m.currentScreen == engineView)) NativeBridge.closeScreen();
            return;
        }
        // r4: vanilla's own GuiCrafting over a workbench the mod made on the client (no window from the server): the
        // engine's crafting table screen, recipe book and all, as vanilla's class is the same screen whoever made its
        // container - its grid the client's, its clicks under the container's window id
        if (s.getClass() == net.minecraft.client.gui.inventory.GuiCrafting.class && ((GuiContainer) s).inventorySlots != null
            && Engine.openLocalWindow("minecraft:crafting_table", ((GuiContainer) s).inventorySlots.windowId,
                                      net.minecraft.client.resources.I18n.format("container.crafting"))) {
            m.currentScreen = s;
            return;
        }
        int handle = HANDLES.getAndIncrement();
        SCREENS.put(handle, s);
        try { s.setWorldAndResolution(m, screenW, screenH); }
        catch (Throwable t) { Host.log(1, "forge: a screen's initGui failed: " + t); Host.logThrowable(t); SCREENS.remove(handle); return; }
        m.currentScreen = s;
        shown = handle;
        if (s instanceof GuiContainer && ((GuiContainer) s).inventorySlots != null) { pending = handle; return; }
        NativeBridge.showScreen(handle, false, 0, screenW, screenH, new int[0]);
    }

    private static volatile int pending;

    /** a GuiContainer that displayGuiScreen showed is put up now, with its window id */
    public static void flushPending() {
        int handle = pending;
        if (handle == 0) return;
        pending = 0;
        GuiScreen s = SCREENS.get(handle);
        if (!(s instanceof GuiContainer) || shown != handle) return;
        GuiContainer g = (GuiContainer) s;
        int[] d = describe(handle, g);
        int[] slots = java.util.Arrays.copyOfRange(d, 5, d.length);
        NativeBridge.showScreen(handle, true, g.inventorySlots.windowId, g.getXSize(), g.getYSize(), slots);
    }

    /** one layer of a frame: 0 the background (and a GuiContainer's buttons, as drawScreen draws them before the
     *  slots), 1 the foreground, drawn translated to the container's corner. {int[] ops, String[] strings} */
    public static Object[] clientDraw(int handle, int layer, int mx, int my, float partial) {
        slopcraft.forge.client.Textures.flush();   // the mod's own textures, on the thread that draws
        Minecraft.getMinecraft().sc_display();
        GuiScreen s = SCREENS.get(handle);
        GuiOps.begin();
        try {
            // ForgeHooksClient.drawScreen's DrawScreenEvent.Pre and Post around the whole of drawScreen (an overlay
            // like JEI's item list draws in Post), and a container's BackgroundDrawnEvent after the engine's shade
            if (s instanceof GuiContainer) {
                GuiContainer g = (GuiContainer) s;
                if (layer == 0) {
                    post(new net.minecraftforge.client.event.GuiScreenEvent.DrawScreenEvent.Pre(s, mx, my, partial));
                    post(new net.minecraftforge.client.event.GuiScreenEvent.BackgroundDrawnEvent(s));
                    g.sc_background(partial, mx, my);
                    g.sc_buttons(mx, my, partial);
                }
                else if (layer == 1) g.sc_foreground(mx, my);
                else {
                    g.sc_post(mx, my, partial);
                    post(new net.minecraftforge.client.event.GuiScreenEvent.DrawScreenEvent.Post(s, mx, my, partial));
                }
            } else if (s != null && layer == 0) {
                if (!post(new net.minecraftforge.client.event.GuiScreenEvent.DrawScreenEvent.Pre(s, mx, my, partial)))
                    s.drawScreen(mx, my, partial);
                post(new net.minecraftforge.client.event.GuiScreenEvent.DrawScreenEvent.Post(s, mx, my, partial));
            }
        } catch (Throwable t) {
            Host.log(1, "forge: " + s.getClass().getName() + " failed to draw: " + t);
        }
        return GuiOps.end();
    }

    private static boolean post(net.minecraftforge.fml.common.eventhandler.Event e) {
        try { return net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(e); }
        catch (Throwable t) { Host.log(1, "forge: " + e.getClass().getName() + ": " + t); return false; }
    }

    /* ================================================================== the engine's own screens' GuiScreenEvents
     *
     * The inventory, a chest, the pause menu are the engine's, drawn and clicked in C; to a mod they are vanilla's
     * screens, and Forge posts its GuiScreenEvents for them as for any: InitGuiEvent when one opens or is resized
     * (where a mod adds a button of its own to it), DrawScreenEvent and BackgroundDrawnEvent each frame (where an
     * overlay like JEI's item list draws, beside a container), MouseInputEvent and KeyboardInputEvent before the
     * screen gets its input (an overlay takes a click or a key that is its own), ActionPerformedEvent for a button.
     * The screen a mod sees is an object of vanilla's class for it (GuiInventory, GuiChest, GuiIngameMenu, made
     * without its constructor) standing where the engine's stands - its size, and a container's guiLeft, guiTop,
     * xSize and ySize - with the buttons mods added; what mods draw is recorded and drawn over the engine's screen,
     * and a button of theirs is pressed in the engine's loop over the buttonList, after the screen's own, and handed
     * to the screen's actionPerformed as vanilla's mouseClicked hands it (src/game.c screen_mods_press). */
    private static GuiScreen engineView;
    private static String engineName;
    /** [forgegui5] the view of the engine screen a press was under way on when another replaced it (its close's a 1):
     *  vanilla's mouseClicked goes on over that old screen object's buttonList, so the events of its loop (what with
     *  64, game.h GSE_OLD) are posted with it - its gui, its list with the mods' buttons on it */
    private static GuiScreen pressView;

    private static GuiScreen engineView(String name, int[] geom, int width, int height, boolean open) {
        if (name == null) return null;
        if (open || engineView == null || !name.equals(engineName)) {
            GuiScreen t = token(name);
            if (t == null) { engineView = null; engineName = null; return null; }
            engineView = t;
            engineName = name;
            open = true;
        }
        Minecraft m = Minecraft.getMinecraft();
        m.sc_display();
        engineView.sc_engineView(m, width, height);
        // Minecraft.currentScreen is the screen that is up: what a key binding's KeyConflictContext.GUI asks, and
        // where JEI looks for the slot under the pointer
        m.currentScreen = engineView;
        if (engineView instanceof GuiContainer && geom != null && geom.length >= 4) {
            GuiContainer g = (GuiContainer) engineView;
            g.sc_engineGeometry(geom[0], geom[1], geom[2], geom[3]);
            if (geom.length >= 6) g.sc_engineSlots(engineSlots(name, geom, open), geom[4]);
            // the recipe book beside the inventory and the crafting table: {visible, xOffset, width, height, tabs}
            // after the slots, what getRecipeGui() answers with (JEI keeps its item list clear of it)
            if (engineView instanceof net.minecraft.client.gui.recipebook.IRecipeShownListener && geom.length >= 6) {
                int at = 6 + geom[5] * 3;
                net.minecraft.client.gui.recipebook.GuiRecipeBook book =
                    ((net.minecraft.client.gui.recipebook.IRecipeShownListener) engineView).func_194310_f();
                if (book != null && geom.length >= at + 5) book.sc_engineState(geom[at] != 0, geom[at + 1], geom[at + 2], geom[at + 3], geom[at + 4]);
                else if (book != null) book.sc_engineState(false, 0, width, height, 0);
            }
        }
        if (open) engineView.sc_buttonList().clear();
        return engineView;
    }

    /* [forgegui] The engine screen's own buttons in the view's buttonList, as vanilla's initGui puts them there: a mod
     * reads them, moves, relabels, hides or removes them (the engine's screen does as the list says: Engine.
     * setScreenButtons), and gets ActionPerformedEvent for them before the screen acts on one. They are drawn and
     * clicked by the engine, so here they draw nothing and are passed over by the clicks the mods' buttons get. */
    public static final class EngineButton extends net.minecraft.client.gui.GuiButton {
        final int serial;

        EngineButton(int serial, int id, int x, int y, int w, int h, String label) {
            super(id, x, y, w, h, label);
            this.serial = serial;
        }

        @Override
        public void drawButton(Minecraft mc, int mouseX, int mouseY, float partialTicks) {}
    }

    /** the list with the engine screen's own buttons as they are now: each EngineButton of the list brought up to
     *  date, one the engine no longer has taken out, one the list lacks added after the last of them (all of them,
     *  in the engine's order, for a list initGui has just filled) */
    private static void pullEngineButtons(List<net.minecraft.client.gui.GuiButton> list) {
        Object[] r = Engine.screenButtons();
        // [forgegui3] the screen's actionPerformed cleared its buttonList (GuiBeacon's power buttons): the mods' go too
        int clears = r != null && r.length >= 3 && r[2] instanceof int[] && ((int[]) r[2]).length > 0 ? ((int[]) r[2])[0] : listClears;
        if (clears != listClears) {
            listClears = clears;
            list.removeIf(b -> !(b instanceof EngineButton));
        }
        int[] d = r != null && r.length >= 2 ? (int[]) r[0] : new int[0];
        String[] labels = r != null && r.length >= 2 ? (String[]) r[1] : new String[0];
        int n = Math.min(d.length / 8, labels.length);
        Map<Integer, Integer> at = new HashMap<>();
        for (int i = 0; i < n; i++) at.put(d[i * 8], i);
        boolean[] seen = new boolean[n];
        int last = -1;
        for (int k = 0; k < list.size(); k++) {
            if (!(list.get(k) instanceof EngineButton)) continue;
            EngineButton b = (EngineButton) list.get(k);
            Integer i = at.get(b.serial);
            if (i == null || seen[i]) { list.remove(k--); continue; }
            seen[i] = true;
            int o = i * 8;
            b.id = d[o + 1]; b.x = d[o + 2]; b.y = d[o + 3]; b.width = d[o + 4]; b.height = d[o + 5];
            b.enabled = d[o + 6] != 0; b.visible = d[o + 7] != 0;
            b.displayString = labels[i];
            last = k;
        }
        for (int i = 0; i < n; i++) {
            if (seen[i]) continue;
            int o = i * 8;
            EngineButton b = new EngineButton(d[o], d[o + 1], d[o + 2], d[o + 3], d[o + 4], d[o + 5], labels[i]);
            b.enabled = d[o + 6] != 0; b.visible = d[o + 7] != 0;
            list.add(++last, b);
        }
    }

    /** the engine screen's own buttons as the handlers left them in the list */
    private static void pushEngineButtons(List<net.minecraft.client.gui.GuiButton> list) {
        java.util.ArrayList<EngineButton> own = new java.util.ArrayList<>();
        for (net.minecraft.client.gui.GuiButton b : list) if (b instanceof EngineButton) own.add((EngineButton) b);
        int[] d = new int[own.size() * 8];
        String[] labels = new String[own.size()];
        for (int i = 0; i < own.size(); i++) {
            EngineButton b = own.get(i);
            int o = i * 8;
            d[o] = b.serial; d[o + 1] = b.id; d[o + 2] = b.x; d[o + 3] = b.y; d[o + 4] = b.width; d[o + 5] = b.height;
            d[o + 6] = b.enabled ? 1 : 0; d[o + 7] = b.visible ? 1 : 0;
            labels[i] = b.displayString == null ? "" : b.displayString;
        }
        Engine.setScreenButtons(d, labels);
    }

    /** the engine's buttonList.clear()s as pullEngineButtons last saw them */
    private static int listClears;

    /** ActionPerformedEvent.Pre's button (setButton), for its Post: the serial of an engine button (0 for a mod's),
     *  which forge_ext.c reads after GSE_ACTION_PRE */
    public static int actionSerial;
    /** [forgegui3] when GSE_MOD_PRESS pressed a mod's button (its Pre not cancelled): [forgegui4] its place among the
     *  mods' buttons + 1, where the loop goes on from (0 for none), which forge_ext.c reads */
    public static int modPressed;
    private static net.minecraft.client.gui.GuiButton actionButton;
    /** [forgegui2] ... and a mod's button it picked, {id, x, y, width, height, enabled, visible} and its label: the
     *  engine screen's actionPerformed gets it, acting on its id as vanilla's would */
    public static int[] actionData;
    public static String actionLabel;

    private static EngineButton engineButton(List<net.minecraft.client.gui.GuiButton> list, int serial) {
        for (net.minecraft.client.gui.GuiButton b : list)
            if (b instanceof EngineButton && ((EngineButton) b).serial == serial) return (EngineButton) b;
        return null;
    }

    /** GuiScreen.setWorldAndResolution's InitGuiEvent (what 0 Pre, a 1 when the screen is laid out again; 8 Post, a
     *  1 when the list was cleared for initGui) and mouseClicked's ActionPerformedEvent for one of the screen's own
     *  buttons (9 Pre, 10 Post; a its serial, 0 for a mod's), around what the engine's screen does; [forgegui3] 11
     *  the loop past the screen's own buttons, over the mods' (a, b the press; [forgegui4] c the mods' button, by its
     *  place among them, the loop is at). True: Pre was cancelled. */
    private static boolean engineScreenLifecycle(GuiScreen s, int what, int a, int b2, int c) {
        List<net.minecraft.client.gui.GuiButton> list = s.sc_buttonList();
        try {
            pullEngineButtons(list);
            if (what == 0) return post(new net.minecraftforge.client.event.GuiScreenEvent.InitGuiEvent.Pre(s, list));
            if (what == 8) {
                // "this.buttonList.clear(); this.initGui();" ran in the engine: the list is the screen's buttons alone
                if (a != 0) { list.clear(); pullEngineButtons(list); }
                post(new net.minecraftforge.client.event.GuiScreenEvent.InitGuiEvent.Post(s, list));
                return false;
            }
            if (what == 11) {
                // GuiScreen.mouseClicked's loop goes on to the mods' buttons: the next the press is on, from the c-th
                // of them, gets ActionPerformedEvent.Pre ("if (post(event)) break;"), then the press sound of the
                // button it left; the engine's screen then acts on that button, GSE_ACTION_POST (a 0) posts Post with
                // it, and [forgegui4] the engine asks again from the one after it
                modPressed = 0;
                int k = -1;
                for (net.minecraft.client.gui.GuiButton bt : new java.util.ArrayList<>(list)) {
                    if (bt instanceof EngineButton) continue;
                    if (++k < c || !bt.mousePressed(s.mc, a, b2)) continue;
                    net.minecraftforge.client.event.GuiScreenEvent.ActionPerformedEvent.Pre pre =
                        new net.minecraftforge.client.event.GuiScreenEvent.ActionPerformedEvent.Pre(s, bt, list);
                    if (post(pre)) return true;
                    pickAction(pre.getButton());
                    modPressed = k + 1;
                    if (actionButton != null) actionButton.playPressSound(s.mc.getSoundHandler());
                    return false;
                }
                return false;
            }
            EngineButton b = engineButton(list, a);
            if (what == 9) {
                actionSerial = a;
                actionButton = b;
                if (b == null) return false;
                net.minecraftforge.client.event.GuiScreenEvent.ActionPerformedEvent.Pre pre =
                    new net.minecraftforge.client.event.GuiScreenEvent.ActionPerformedEvent.Pre(s, b, list);
                if (post(pre)) return true;
                pickAction(pre.getButton());
                return false;
            }
            net.minecraft.client.gui.GuiButton pressed = b != null ? b : actionButton;
            if (pressed != null)
                post(new net.minecraftforge.client.event.GuiScreenEvent.ActionPerformedEvent.Post(s, pressed, list));
            return false;
        } finally {
            pushEngineButtons(list);
        }
    }

    /** the button ActionPerformedEvent.Pre left (setButton), which the engine's screen acts on: one of its own
     *  (actionSerial), or a mod's ({id, x, y, width, height, enabled, visible} and its label for a stand-in) */
    private static void pickAction(net.minecraft.client.gui.GuiButton picked) {
        actionButton = picked;
        actionSerial = actionButton instanceof EngineButton ? ((EngineButton) actionButton).serial : 0;
        actionData = null;
        actionLabel = null;
        if (actionSerial == 0 && actionButton != null) {
            net.minecraft.client.gui.GuiButton m = actionButton;
            actionData = new int[] {m.id, m.x, m.y, m.width, m.height, m.enabled ? 1 : 0, m.visible ? 1 : 0};
            actionLabel = m.displayString == null ? "" : m.displayString;
        }
    }

    /* The engine's container screen's slots, as the Container of vanilla's class for the screen (ContainerPlayer for
     * GuiInventory, ContainerChest for GuiChest ... made without its constructor, as the screen is) holds them: in
     * the window's order, at the engine's positions, a player's slot over the player's InventoryPlayer at its index
     * and any other reading the engine's slot (Engine.screenSlot), so getSlotUnderMouse().getStack() is what the
     * engine shows there. Made again when the slots change (a creative tab). */
    private static final Map<String, String> CONTAINERS = new HashMap<>();
    static {
        String[] m = {"GuiInventory", "ContainerPlayer", "GuiChest", "ContainerChest", "GuiCrafting", "ContainerWorkbench",
            "GuiFurnace", "ContainerFurnace", "GuiDispenser", "ContainerDispenser", "GuiEnchantment", "ContainerEnchantment",
            "GuiBrewingStand", "ContainerBrewingStand", "GuiMerchant", "ContainerMerchant", "GuiBeacon", "ContainerBeacon",
            "GuiRepair", "ContainerRepair", "GuiHopper", "ContainerHopper", "GuiShulkerBox", "ContainerShulkerBox",
            "GuiScreenHorseInventory", "ContainerHorseInventory"};
        for (int i = 0; i < m.length; i += 2) CONTAINERS.put(m[i], m[i + 1]);
    }
    private static Container engineSlots;
    private static int[] engineLayout;

    /** geom: {guiLeft, guiTop, xSize, ySize, hovered slot, n, (x, y, code) * n}, code -1 - the player's inventory
     *  index for a player's slot, 0 for one of the screen's own */
    private static Container engineSlots(String name, int[] geom, boolean open) {
        int n = geom[5];
        if (n < 0 || geom.length < 6 + n * 3) return null;
        int[] layout = java.util.Arrays.copyOfRange(geom, 5, 6 + n * 3);
        if (!open && engineSlots != null && java.util.Arrays.equals(layout, engineLayout)) return engineSlots;
        Container c = vanillaContainer(CONTAINERS.get(name));
        EntityPlayer p = Minecraft.getMinecraft().player;
        ScreenSlots own = new ScreenSlots(n);
        for (int i = 0; i < n; i++) {
            int x = geom[6 + i * 3], y = geom[7 + i * 3], code = geom[8 + i * 3];
            Slot s = code < 0 && p != null && p.inventory != null ? new Slot(p.inventory, -1 - code, x, y) : new Slot(own, i, x, y);
            s.slotNumber = c.inventorySlots.size();     // Container.addSlotToContainer
            c.inventorySlots.add(s);
            c.inventoryItemStacks.add(ItemStack.EMPTY);
        }
        engineSlots = c;
        engineLayout = layout;
        return c;
    }

    /** an empty Container of vanilla's class (null: a plain one), its own fields as Container's constructor leaves them */
    private static Container vanillaContainer(String simpleName) {
        Container plain = new Container() {
            @Override public boolean canInteractWith(EntityPlayer playerIn) { return true; }
        };
        if (simpleName == null) return plain;
        try {
            Class<?> k = Class.forName("net.minecraft.inventory." + simpleName, false, Guis.class.getClassLoader());
            if (!Container.class.isAssignableFrom(k)) return plain;
            Container c = (Container) Reflect.allocate(k);
            for (java.lang.reflect.Field f : Container.class.getDeclaredFields()) {
                if (java.lang.reflect.Modifier.isStatic(f.getModifiers())) continue;
                f.setAccessible(true);
                f.set(c, f.get(plain));
            }
            return c;
        } catch (Throwable t) {
            return plain;
        }
    }

    /** the engine's container screen's own slots, read where it keeps them */
    private static final class ScreenSlots extends net.minecraft.inventory.InventoryBasic {
        private final byte[][] seen;
        private final ItemStack[] made;

        ScreenSlots(int n) {
            super("container", false, Math.max(1, n));
            seen = new byte[Math.max(1, n)][];
            made = new ItemStack[Math.max(1, n)];
        }

        @Override
        public ItemStack getStackInSlot(int index) {
            if (index < 0 || index >= seen.length) return ItemStack.EMPTY;
            byte[] b = Engine.screenSlot(index);
            if (b == null) return ItemStack.EMPTY;
            if (seen[index] != null && java.util.Arrays.equals(b, seen[index])) return made[index];
            ItemStack s = Bridge.stackFromNbt(b);
            seen[index] = b;
            made[index] = s;
            return s;
        }
    }

    /** an engine screen was drawn: what the mods draw over it, as GuiOps recorded it ({ops, strings}), or null */
    public static Object[] engineScreenDraw(String name, int[] geom, int width, int height, int mx, int my, float partial) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        slopcraft.forge.client.Textures.flush();
        Minecraft.getMinecraft().sc_display();
        GuiOps.begin();
        try {
            GuiScreen s = engineView(name, geom, width, height, false);
            if (s == null) return GuiOps.end();
            // [forgegui3] the buttonList as the engine's screen has it now (GuiBeacon's power buttons, added by its
            // updateScreen), and as the handlers leave it
            List<net.minecraft.client.gui.GuiButton> list = s.sc_buttonList();
            pullEngineButtons(list);
            try {
                post(new net.minecraftforge.client.event.GuiScreenEvent.DrawScreenEvent.Pre(s, mx, my, partial));
                post(new net.minecraftforge.client.event.GuiScreenEvent.BackgroundDrawnEvent(s));
                for (net.minecraft.client.gui.GuiButton b : new java.util.ArrayList<>(list)) b.drawButton(s.mc, mx, my, partial);
                for (net.minecraft.client.gui.GuiLabel l : new java.util.ArrayList<>(s.sc_labelList())) l.drawLabel(s.mc, mx, my);
                post(new net.minecraftforge.client.event.GuiScreenEvent.DrawScreenEvent.Post(s, mx, my, partial));
            } finally {
                pushEngineButtons(list);
            }
        } catch (Throwable t) {
            Host.log(1, "forge: drawing over " + name + ": " + t);
        } finally {
            Host.setLogicalServer(saved);
        }
        return GuiOps.end();
    }

    /** what happened to an engine screen (game.h GSE_*): 0 opened or resized (InitGuiEvent.Pre; 8 its Post, 9 and 10
     *  ActionPerformedEvent for its own button: engineScreenLifecycle), 2 a press (a, b the point, c the
     *  button), 3 a release, 4 a key (a the key, b the char), 5 the wheel (a notches), 6 closed, 7 the screen has
     *  had the key of 4 and is still up (KeyboardInputEvent.Post, where JEI shows the recipes of the slot under the
     *  pointer), [forgegui3] 11 the mods' buttons for a press (engineScreenLifecycle), 16, 17, 18 the screen has had
     *  the press, release or wheel of 2, 3, 5 and is still up (MouseInputEvent.Post). True when a mod took the input,
     *  which the engine's screen then does not get. */
    public static boolean engineScreenInput(String name, int what, int a, int b, int c, int[] geom, int width, int height) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        try {
            boolean old = (what & 64) != 0;
            what &= ~64;
            if (what == 6) {
                Minecraft m = Minecraft.getMinecraft();
                if (m.currentScreen != null && m.currentScreen == engineView) m.currentScreen = null;
                if (a != 0) pressView = engineView;
                engineView = null; engineName = null; engineSlots = null; engineLayout = null;
                return false;
            }
            if (old) {   // [forgegui5] the press's old screen: its loop's Pre and the mods' buttons on it, no other
                return pressView != null && (what == 9 || what == 11) && engineScreenLifecycle(pressView, what, a, b, c);
            }
            if (what == 0 || (what >= 8 && what <= 11)) {
                GuiScreen v = engineView(name, geom, width, height, what == 0 && a == 0);
                return v != null && engineScreenLifecycle(v, what, a, b, c);
            }
            GuiScreen s = engineView(name, geom, width, height, false);
            if (s == null) return false;
            if (what >= 16 && what <= 18) {   // GuiScreen.handleInput: Post after handleMouseInput, the screen still up
                post(new net.minecraftforge.client.event.GuiScreenEvent.MouseInputEvent.Post(s));
                return false;
            }
            if (what < 2 || what > 7) return false;
            if (what == 4 || what == 7) {
                org.lwjgl.input.Keyboard.sc_event((char) b, a, true);
                if (what == 4) return post(new net.minecraftforge.client.event.GuiScreenEvent.KeyboardInputEvent.Pre(s));
                return post(new net.minecraftforge.client.event.GuiScreenEvent.KeyboardInputEvent.Post(s));
            }
            int x = what == 5 ? -1 : a, y = what == 5 ? -1 : b;
            if (what == 5) { int[] st = Engine.mouse(); x = 0; y = 0; if (st != null && st.length >= 5) { mouseAt(s, st); x = sx; y = sy; } }
            mouseEvent(s, what == 5 ? -1 : c, what == 2, x, y, what == 5 ? Integer.signum(a) * 120 : 0);
            // MouseInputEvent.Pre; the buttons (the mods' after the screen's own: what 11) and Post (16 - 18) follow
            // as the engine's screen has the input
            return post(new net.minecraftforge.client.event.GuiScreenEvent.MouseInputEvent.Pre(s));
        } catch (Throwable t) {
            Host.log(1, "forge: input on " + name + ": " + t);
            return false;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    private static int sx, sy;
    /** the pointer in a screen's scaled coordinates, from the engine's {x, y from the bottom, buttons, width, height} */
    private static void mouseAt(GuiScreen s, int[] st) {
        int dw = Math.max(1, st[3]), dh = Math.max(1, st[4]);
        sx = st[0] * s.width / dw;
        sy = s.height - st[1] * s.height / dh - 1;
    }

    /** LWJGL's Mouse event for a point of the scaled screen: in window pixels from the bottom, rounded so that
     *  vanilla's GuiScreen.handleMouseInput scales it back to the same point. Minecraft.displayWidth/Height are the
     *  window's as the event is handed over. */
    private static void mouseEvent(GuiScreen s, int button, boolean down, int x, int y, int wheel) {
        Minecraft m = Minecraft.getMinecraft();
        int[] st = Engine.mouse();
        int dw = st != null && st.length >= 5 && st[3] > 0 ? st[3] : Math.max(1, s.width * 2);
        int dh = st != null && st.length >= 5 && st[4] > 0 ? st[4] : Math.max(1, s.height * 2);
        m.displayWidth = dw;
        m.displayHeight = dh;
        int w = Math.max(1, s.width), h = Math.max(1, s.height);
        int ex = (int) (((long) x * dw + w - 1) / w);
        int ey = (int) (((long) (h - 1 - y) * dh + h - 1) / h);
        org.lwjgl.input.Mouse.sc_event(button, down, ex, ey, wheel);
    }

    /** vanilla's input for a screen of the mod's own: GuiScreen.handleMouseInput with LWJGL's event, which a screen
     *  overrides to scroll its list (Forge's GuiConfig, GuiSlot) */
    private static void mouseInput(GuiScreen s, int button, boolean down, int x, int y, int wheel) throws java.io.IOException {
        mouseEvent(s, button, down, x, y, wheel);
        if (net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(new net.minecraftforge.client.event.GuiScreenEvent.MouseInputEvent.Pre(s))) return;
        s.handleMouseInput();
        if (Minecraft.getMinecraft().currentScreen == s)
            net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(new net.minecraftforge.client.event.GuiScreenEvent.MouseInputEvent.Post(s));
    }

    /** true when the mod's screen took the click (a GuiContainer's button: the engine's slots do not get it) */
    public static boolean clientMouse(int handle, int x, int y, int button, boolean down) {
        GuiScreen s = SCREENS.get(handle);
        if (s == null) return false;
        try {
            if (s instanceof GuiContainer) return down && ((GuiContainer) s).sc_buttonClick(x, y, button);
            mouseInput(s, button, down, x, y, 0);
            return true;
        } catch (Throwable t) { Host.log(1, "forge: " + s.getClass().getName() + " failed a click: " + t); Host.logThrowable(t); return false; }
    }

    /** the pointer moved with a button held: mouseClickMove, a slider's drag, a list's scroll bar */
    public static void clientDrag(int handle, int x, int y, int button) {
        GuiScreen s = SCREENS.get(handle);
        if (s == null || s instanceof GuiContainer) return;
        try { mouseInput(s, -1, false, x, y, 0); }
        catch (Throwable t) { Host.log(1, "forge: " + s.getClass().getName() + " failed a drag: " + t); }
    }

    /** the wheel, an event a notch in LWJGL's units (120; up is positive), as Windows delivers it: a list scrolls */
    public static void clientWheel(int handle, int x, int y, int notches) {
        GuiScreen s = SCREENS.get(handle);
        if (s == null || s instanceof GuiContainer) return;
        try { for (int i = 0; i < Math.abs(notches) && SCREENS.get(handle) == s; i++) mouseInput(s, -1, false, x, y, Integer.signum(notches) * 120); }
        catch (Throwable t) { Host.log(1, "forge: " + s.getClass().getName() + " failed a scroll: " + t); }
    }

    /** doesGuiPauseGame, as the screen is put up */
    public static boolean clientPauses(int handle) {
        GuiScreen s = SCREENS.get(handle);
        if (s == null || s instanceof GuiContainer) return false;
        try { return s.doesGuiPauseGame(); } catch (Throwable t) { return false; }
    }

    /** true when the mod's screen took the key: always for a screen of its own; for a GuiContainer, when the key
     *  did not reach vanilla's GuiContainer.keyTyped (Esc, E, the hotbar - the engine's container screen does those) */
    public static boolean clientKey(int handle, char c, int key) {
        GuiScreen s = SCREENS.get(handle);
        if (s == null) return false;
        try {
            org.lwjgl.input.Keyboard.sc_event(c, key, true);
            if (s instanceof GuiContainer) return ((GuiContainer) s).sc_containerKey(c, key);
            s.sc_keyTyped(c, key);
            return true;
        } catch (Throwable t) { Host.log(1, "forge: " + s.getClass().getName() + " failed a key: " + t); return false; }
    }

    public static void clientTick(int handle) {
        GuiScreen s = SCREENS.get(handle);
        if (s == null) return;
        try { s.updateScreen(); } catch (Throwable t) { Host.log(1, "forge: " + s.getClass().getName() + " failed to tick: " + t); }
    }

    public static void clientResize(int handle, int width, int height) {
        GuiScreen s = SCREENS.get(handle);
        screenW = width;
        screenH = height;
        if (s == null) return;
        try { s.setWorldAndResolution(Minecraft.getMinecraft(), width, height); }
        catch (Throwable t) { Host.log(1, "forge: " + s.getClass().getName() + " failed to lay out: " + t); }
    }

    /** the window's slot index holds this stack now: into the screen's client Container, as vanilla's
     *  NetHandlerPlayClient.handleSetSlot puts it (Container.putStackInSlot) */
    public static void clientSlot(int handle, int index, byte[] nbt) {
        GuiScreen s = SCREENS.get(handle);
        if (!(s instanceof GuiContainer)) return;
        Container c = ((GuiContainer) s).inventorySlots;
        if (c == null || index < 0 || index >= c.inventorySlots.size()) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        try { c.putStackInSlot(index, Bridge.stackFromNbt(nbt)); }
        catch (Throwable t) { Host.log(1, "forge: " + c.getClass().getName() + ".putStackInSlot failed: " + t); }
        finally { Host.setLogicalServer(saved); }
    }

    /** the client Container's slot rules, which vanilla's client predicts a click with: op 0 isItemValid(stack),
     *  1 getSlotStackLimit (getItemStackLimit for a stack), 2 canTakeStack(the client's player); -1: no answer */
    public static int clientSlotRule(int handle, int index, int op, byte[] nbt) {
        GuiScreen s = SCREENS.get(handle);
        if (!(s instanceof GuiContainer)) return -1;
        Container c = ((GuiContainer) s).inventorySlots;
        if (c == null || index < 0 || index >= c.inventorySlots.size()) return -1;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(false);
        try {
            Slot slot = c.getSlot(index);
            switch (op) {
            case 0: return slot.isItemValid(Bridge.stackFromNbt(nbt)) ? 1 : 0;
            case 1: {
                ItemStack st = Bridge.stackFromNbt(nbt);
                return st.isEmpty() ? slot.getSlotStackLimit() : slot.getItemStackLimit(st);
            }
            case 2: return slot.canTakeStack(Minecraft.getMinecraft().player) ? 1 : 0;
            default: return -1;
            }
        } catch (Throwable t) {
            Host.log(1, "forge: " + c.getClass().getName() + "'s slot rule failed: " + t);
            return -1;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    public static void clientClosed(int handle) {
        GuiScreen s = SCREENS.remove(handle);
        if (shown == handle) shown = 0;
        // the same screen shown again (JEI's recipes showing another focus: displayGuiScreen(this)) is still up, and
        // vanilla's displayGuiScreen closes only a screen it replaces with another
        if (s != null && SCREENS.containsValue(s)) return;
        Minecraft m = Minecraft.getMinecraft();
        if (m.currentScreen == s) m.currentScreen = null;
        if (s == null) return;
        try { s.onGuiClosed(); } catch (Throwable t) { Host.log(1, "forge: " + s.getClass().getName() + " failed to close: " + t); }
    }
}
