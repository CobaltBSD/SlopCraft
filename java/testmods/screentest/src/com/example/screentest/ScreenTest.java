/* ScreenTest - a Forge mod written against the real API, the acceptance test for the Forge layer's view of the engine's
 * own screens and HUD (docs/manual ch. 19, [forgegui]): InitGuiEvent.Pre before the pause menu is laid out and Post
 * after it with vanilla's buttons in buttonList, which it relabels, moves and removes; ActionPerformedEvent for
 * vanilla's buttons (Options' Pre cancelled: the options screen does not open); RenderGameOverlayEvent.BossInfo per
 * boss bar with its increment; WorldEvent.PotentialSpawns in a vanilla world, its zombies taken out; ForceChunkEvent
 * and UnforceChunkEvent of every ticket, its own and a Lua mod's. [forgegui2] The options screen's buttonList: its
 * sliders and option buttons with the others (GuiOptions' FOV slider, id 2, first); ActionPerformedEvent.Pre for the
 * slider, setButton to a button of its own the screen then gets (id 301: no action, Post with it), and for Video
 * Settings setButton to one of its own with Done's id 200 (the screen acts on it: back to the pause menu).
 * [forgegui3] Its own buttons' presses reach the screen's actionPerformed as Forge's mouseClicked hands them over: on
 * the pause menu its "Mod4" (id 4, Back to Game's: the menu closes) and "Mine" (99, whose Pre's setButton picks the
 * Options button: the options open); GuiBeacon's buttons in its buttonList (confirm -1 and cancel -2 from initGui,
 * the power buttons 100 on from updateScreen, in the list InitGuiEvent.Post handed over, as DrawScreenEvent finds
 * it), a power button moved by the Pre of its own button "B70" and pressed where it was moved to (the power chosen:
 * the list cleared and made again, "B70" gone), then cancel. [forgegui4] Every button under a press goes through
 * Pre, actionPerformed and Post, in buttonList's order: its "M302" and "M303" over GuiOptions' FOV slider each get
 * theirs after the slider's. [forgegui5] Its "Late" (id 98) lies under "Mod4" on the pause menu, after it in the list:
 * Mod4's action closes the menu, and the loop goes on over the old screen object - Late's Pre has the pause menu
 * InitGuiEvent.Post handed over as its gui and that list's buttons as its buttonList (the event's copy of it, as
 * Forge's ActionPerformedEvent makes one), while mc.currentScreen is null; no Post.
 *
 * It writes config/screentest.txt, a line per thing seen:
 *   init.pre <list size> / init.post <list size> <first button's label>   the pause menu opened (Pre: 0, empty)
 *   action.pre <id> / action.post <id>                                     a vanilla button pressed (0 Options:
 *                                                                          cancelled, no post)
 *   boss <name> <x> <y> <increment>                                        once per bar's name
 *   spawns <type> <n> zombie=<0|1>                                         once per creature type
 *   force <mod> <x> <z> / unforce <mod> <x> <z>                            each ticket event
 *   options.post <list size> <first id> <has 200> / options.pre <id> <label> / options.post.action <id>
 *   open <screen's class or null>                                          each GuiOpenEvent (GuiBox: the one
 *                                                                          /screentestgui opens through FML's OpenGui;
 *                                                                          GuiEmpty: "/screentestgui empty"'s)
 *   server.empty <the player's openContainer is it> <it has a window id>   after "/screentestgui empty" opened a
 *                                                                          Container with no slots
 *   beacon.init <size> <first id> <second id> / beacon.draw <size> <ids> / beacon.pre <id> <size> /
 *   beacon.post <id> <size>                                                GuiBeacon's buttonList
 *   late.pre <same gui> <same buttons> <Mod4 in it> <currentScreen>       Late's Pre on the closed pause menu
 * At the server's tick 40 it forces chunk (20, 20) with a ticket of its own and at tick 60 lets it go. The Options
 * button's Pre is cancelled the first time only. */
package com.example.screentest;

import java.io.File;
import java.io.FileWriter;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiButton;
import net.minecraft.client.gui.GuiIngameMenu;
import net.minecraft.client.gui.GuiOptions;
import net.minecraft.client.gui.GuiScreen;
import net.minecraft.client.gui.inventory.GuiBeacon;
import net.minecraft.entity.monster.EntityZombie;
import net.minecraft.util.math.ChunkPos;
import net.minecraft.world.World;
import net.minecraft.world.biome.Biome;
import net.minecraftforge.client.event.GuiOpenEvent;
import net.minecraftforge.client.event.GuiScreenEvent;
import net.minecraftforge.client.event.RenderGameOverlayEvent;
import net.minecraftforge.common.ForgeChunkManager;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.world.WorldEvent;
import net.minecraftforge.fml.common.FMLCommonHandler;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;

@Mod(modid = ScreenTest.MODID, name = "ScreenTest", version = "1.0.0", acceptedMinecraftVersions = "[1.12.2]")
public class ScreenTest {
    public static final String MODID = "screentest";

    @Mod.Instance(MODID)
    public static ScreenTest instance;

    private static File out;
    private static final Set<String> once = new HashSet<>();
    private static int serverTicks;
    private static ForgeChunkManager.Ticket ticket;
    private static GuiButton mine301, mine200;
    private static List<GuiButton> beaconList;
    private static GuiScreen pauseMenu;
    private static List<GuiButton> pauseList;

    static synchronized void log(String line) {
        try (FileWriter w = new FileWriter(out, true)) {
            w.write(line + "\n");
        } catch (Exception e) {
            // nothing to do
        }
    }

    static synchronized boolean first(String key) { return once.add(key); }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        out = new File(e.getModConfigurationDirectory(), "screentest.txt");
        out.delete();
        MinecraftForge.EVENT_BUS.register(this);
        ForgeChunkManager.setForcedChunkLoadingCallback(this, (tickets, world) -> {});
        net.minecraftforge.fml.common.network.NetworkRegistry.INSTANCE.registerGuiHandler(this, new BoxHandler());
    }

    /* A screen the server opens through FML's OpenGui (EntityPlayer.openGui with a container): the client builds it
     * with getClientGuiElement and shows it through displayGuiScreen, so GuiOpenEvent sees it once ("open GuiBox") */
    public static final int GUI_BOX = 7;

    /** the player's 36 inventory slots, as a mod's container usually has them under its own */
    public static class Box extends net.minecraft.inventory.Container {
        public Box(net.minecraft.entity.player.InventoryPlayer inv) {
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 9; c++) addSlotToContainer(new net.minecraft.inventory.Slot(inv, c + r * 9 + 9, 8 + c * 18, 84 + r * 18));
            for (int c = 0; c < 9; c++) addSlotToContainer(new net.minecraft.inventory.Slot(inv, c, 8 + c * 18, 142));
        }
        @Override public boolean canInteractWith(net.minecraft.entity.player.EntityPlayer p) { return true; }
    }

    public static class GuiBox extends net.minecraft.client.gui.inventory.GuiContainer {
        public GuiBox(net.minecraft.entity.player.InventoryPlayer inv) { super(new Box(inv)); }
        @Override protected void drawGuiContainerBackgroundLayer(float partialTicks, int mouseX, int mouseY) {}
    }

    /* The same with a Container that has no slots at all (a mod's screen of buttons and text whose server half only
     * says who may keep it open): FML opens it like any other */
    public static final int GUI_EMPTY = 8;

    public static class Empty extends net.minecraft.inventory.Container {
        @Override public boolean canInteractWith(net.minecraft.entity.player.EntityPlayer p) { return true; }
    }

    public static class GuiEmpty extends net.minecraft.client.gui.inventory.GuiContainer {
        public GuiEmpty() { super(new Empty()); }
        @Override protected void drawGuiContainerBackgroundLayer(float partialTicks, int mouseX, int mouseY) {}
    }

    public static class BoxHandler implements net.minecraftforge.fml.common.network.IGuiHandler {
        @Override public Object getServerGuiElement(int id, net.minecraft.entity.player.EntityPlayer p, World w, int x, int y, int z) {
            return id == GUI_BOX ? new Box(p.inventory) : id == GUI_EMPTY ? new Empty() : null;
        }
        @Override public Object getClientGuiElement(int id, net.minecraft.entity.player.EntityPlayer p, World w, int x, int y, int z) {
            return id == GUI_BOX ? new GuiBox(p.inventory) : id == GUI_EMPTY ? new GuiEmpty() : null;
        }
    }

    @Mod.EventHandler
    public void serverStarting(net.minecraftforge.fml.common.event.FMLServerStartingEvent e) {
        e.registerServerCommand(new net.minecraft.command.CommandBase() {
            @Override public String getName() { return "screentestgui"; }
            @Override public String getUsage(net.minecraft.command.ICommandSender s) { return "/screentestgui [empty]"; }
            @Override public int getRequiredPermissionLevel() { return 0; }
            @Override public void execute(net.minecraft.server.MinecraftServer server, net.minecraft.command.ICommandSender sender,
                                          String[] args) throws net.minecraft.command.CommandException {
                net.minecraft.entity.player.EntityPlayerMP p = getCommandSenderAsPlayer(sender);
                boolean empty = args.length > 0 && args[0].equals("empty");
                p.openGui(ScreenTest.instance, empty ? GUI_EMPTY : GUI_BOX, p.world, (int) p.posX, (int) p.posY, (int) p.posZ);
                if (empty) log("server.empty " + (p.openContainer instanceof Empty) + " " + (p.openContainer.windowId > 0));
            }
        });
    }

    @SubscribeEvent
    public void initPre(GuiScreenEvent.InitGuiEvent.Pre e) {
        if (e.getGui() instanceof GuiIngameMenu) log("init.pre " + e.getButtonList().size());
    }

    @SubscribeEvent
    public void initPost(GuiScreenEvent.InitGuiEvent.Post e) {
        if (!(e.getGui() instanceof GuiIngameMenu)) return;
        List<GuiButton> l = e.getButtonList();
        log("init.post " + l.size() + " " + (l.isEmpty() ? "-" : l.get(0).displayString));
        for (GuiButton b : l) {
            if (b.id == 4) { b.displayString = "Resume!"; b.y -= 4; }   // Back to Game
        }
        l.removeIf(b -> b.id == 7);   // Open to LAN
        l.add(new GuiButton(99, 2, 2, 40, 20, "Mine"));
        l.add(new GuiButton(4, 2, 26, 40, 20, "Mod4"));   // Back to Game's id: GuiIngameMenu.actionPerformed acts on it
        l.add(new GuiButton(98, 2, 26, 40, 20, "Late"));  // [forgegui5] under Mod4, after it: pressed on the closed menu
        pauseMenu = e.getGui();
        pauseList = l;
    }

    @SubscribeEvent
    public void open(GuiOpenEvent e) {
        log("open " + (e.getGui() == null ? "null" : e.getGui().getClass().getSimpleName()));
    }

    @SubscribeEvent
    public void beaconPost(GuiScreenEvent.InitGuiEvent.Post e) {
        if (!(e.getGui() instanceof GuiBeacon)) return;
        List<GuiButton> l = e.getButtonList();
        log("beacon.init " + l.size() + (l.size() >= 2 ? " " + l.get(0).id + " " + l.get(1).id : ""));
        beaconList = l;
        l.add(new GuiButton(70, 2, 2, 40, 20, "B70"));
    }

    @SubscribeEvent
    public void beaconDraw(GuiScreenEvent.DrawScreenEvent.Post e) {
        // the list InitGuiEvent handed over, read later: the power buttons updateScreen added are in it
        if (!(e.getGui() instanceof GuiBeacon) || beaconList == null || beaconList.size() < 4 || !first("beacon.draw")) return;
        StringBuilder ids = new StringBuilder();
        for (GuiButton b : beaconList) ids.append(' ').append(b.id);
        log("beacon.draw " + beaconList.size() + ids);
    }

    @SubscribeEvent
    public void optionsPost(GuiScreenEvent.InitGuiEvent.Post e) {
        if (!(e.getGui() instanceof GuiOptions)) return;
        List<GuiButton> l = e.getButtonList();
        boolean done = false;
        for (GuiButton b : l) done |= b.id == 200;
        log("options.post " + l.size() + " " + (l.isEmpty() ? -1 : l.get(0).id) + " " + done);
        l.removeIf(b -> b.id == 104);   // Snooper Settings
        mine301 = new GuiButton(301, 2, 2, 40, 20, "M301");
        mine200 = new GuiButton(200, 2, 26, 40, 20, "M200");
        l.add(mine301);
        l.add(mine200);
        GuiButton fov = l.get(0);   // [forgegui4] two over the FOV slider: pressed with it, after it
        l.add(new GuiButton(302, fov.x, fov.y, fov.width, fov.height, "M302"));
        l.add(new GuiButton(303, fov.x, fov.y, fov.width, fov.height, "M303"));
    }

    @SubscribeEvent
    public void actionPre(GuiScreenEvent.ActionPerformedEvent.Pre e) {
        if (e.getGui() instanceof GuiBeacon) {
            log("beacon.pre " + e.getButton().id + " " + e.getButtonList().size());
            if (e.getButton().id == 70)   // move the Haste button (101) beside it
                for (GuiButton b : e.getButtonList()) if (b.id == 101) { b.x = 2; b.y = 26; }
            return;
        }
        if (e.getGui() instanceof GuiOptions) {
            log("options.pre " + e.getButton().id + " " + e.getButton().displayString);
            if (e.getButton().id == 2) e.setButton(mine301);        // the FOV slider: the screen gets the mod's button
            else if (e.getButton().id == 101) e.setButton(mine200); // Video Settings: the mod's button of Done's id
            return;
        }
        if (!(e.getGui() instanceof GuiIngameMenu)) return;
        log("action.pre " + e.getButton().id + " " + e.getButton().displayString);
        if (e.getButton().id == 0 && first("cancel options")) e.setCanceled(true);   // Options: not opened, once
        if (e.getButton().id == 99)   // its own button: the screen gets the Options button instead
            for (GuiButton b : e.getButtonList()) if (b.id == 0) e.setButton(b);
        if (e.getButton().id == 98) {   // [forgegui5] Mod4 closed the menu: the loop's old screen and its list
            boolean mod4 = false;
            for (GuiButton b : e.getButtonList()) mod4 |= b.id == 4 && "Mod4".equals(b.displayString);
            GuiScreen cur = Minecraft.getMinecraft().currentScreen;
            log("late.pre " + (e.getGui() == pauseMenu) + " " + e.getButtonList().equals(pauseList) + " " + mod4 + " "
                + (cur == null ? "null" : cur.getClass().getSimpleName()));
        }
    }

    @SubscribeEvent
    public void actionPost(GuiScreenEvent.ActionPerformedEvent.Post e) {
        if (e.getGui() instanceof GuiIngameMenu) log("action.post " + e.getButton().id);
        if (e.getGui() instanceof GuiBeacon) log("beacon.post " + e.getButton().id + " " + e.getButtonList().size());
        if (e.getGui() instanceof GuiOptions) log("options.post.action " + e.getButton().id + " " + e.getButton().displayString);
    }

    @SubscribeEvent
    public void boss(RenderGameOverlayEvent.BossInfo e) {
        String name = e.getBossInfo().getName().getUnformattedText();
        if (first("boss " + name)) log("boss " + name + " " + e.getX() + " " + e.getY() + " " + e.getIncrement());
        e.setIncrement(25);
    }

    @SubscribeEvent
    public void spawns(WorldEvent.PotentialSpawns e) {
        List<Biome.SpawnListEntry> l = e.getList();
        boolean zombie = false;
        for (Biome.SpawnListEntry s : l) zombie |= s.entityClass == EntityZombie.class;
        if (first("spawns " + e.getType())) log("spawns " + e.getType() + " " + l.size() + " zombie=" + (zombie ? 1 : 0));
        l.removeIf(s -> s.entityClass == EntityZombie.class);
    }

    @SubscribeEvent
    public void force(ForgeChunkManager.ForceChunkEvent e) {
        log("force " + e.getTicket().getModId() + " " + e.getLocation().x + " " + e.getLocation().z);
    }

    @SubscribeEvent
    public void unforce(ForgeChunkManager.UnforceChunkEvent e) {
        log("unforce " + e.getTicket().getModId() + " " + e.getLocation().x + " " + e.getLocation().z);
    }

    @SubscribeEvent
    public void serverTick(TickEvent.ServerTickEvent e) {
        if (e.phase != TickEvent.Phase.END) return;
        serverTicks++;
        World w = FMLCommonHandler.instance().getMinecraftServerInstance().getWorld(0);
        if (serverTicks == 40 && w != null) {
            ticket = ForgeChunkManager.requestTicket(this, w, ForgeChunkManager.Type.NORMAL);
            if (ticket != null) ForgeChunkManager.forceChunk(ticket, new ChunkPos(20, 20));
            else log("no ticket");
        }
        if (serverTicks == 60 && ticket != null) ForgeChunkManager.unforceChunk(ticket, new ChunkPos(20, 20));
    }
}
