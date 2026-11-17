/* FluidMix - a Forge mod written against the real API, the Forge half of the combined fluid test (sh tests/run.sh
 * fluidmix; its Lua half is tests/fluidmix/fluidmixlua, in the same game dir): Forge has one FluidRegistry, one
 * universal bucket and one event bus, and so has the engine with both front ends.
 *
 *   (a) FluidEvent both ways: a FluidTank of this mod's, tied to a tile entity, fills and drains (FluidTank posts
 *       FluidFillingEvent / FluidDrainingEvent: the Lua handlers hear them); the Lua mod's tank posts its own, which
 *       the @SubscribeEvent below hears with no tank (a Lua object).
 *   (b) the universal bucket: this mod enables it (FluidRegistry.enableUniversalBucket in its static initialiser, as
 *       Forge asks) next to a Lua mod whose fluid has a bucket - one item, forge:bucketfilled, the registry's entry
 *       and ForgeModContainer.universalBucket alike, with its number, its saved name, and both mods' fluids fillable.
 *   (c) a Lua fluid seen from Java: FluidRegistry.getFluid by name, FluidUtil.getFluidContained of its filled bucket,
 *       a Java FluidTank taking it.
 *
 * It writes config/fluidmix.txt, a line per check ("ok <what>" or "bad <what> <details>") and per event heard:
 *   heard <filling|draining> <fluid> <amount> <event amount> <x> <y> <z> <tank: java|null>
 * At the server's tick 30 it runs (b) and (c) and fills and drains its tank at (10, 70, 10); the Lua mod's tank fills
 * and drains at (5, 70, 5) at its tick 40. "done" at tick 60. */
package com.example.fluidmix;

import java.io.File;
import java.io.FileWriter;

import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.World;
import net.minecraftforge.common.ForgeModContainer;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fluids.Fluid;
import net.minecraftforge.fluids.FluidEvent;
import net.minecraftforge.fluids.FluidRegistry;
import net.minecraftforge.fluids.FluidStack;
import net.minecraftforge.fluids.FluidTank;
import net.minecraftforge.fluids.FluidUtil;
import net.minecraftforge.fluids.UniversalBucket;
import net.minecraftforge.fluids.capability.IFluidHandlerItem;
import net.minecraftforge.fml.common.FMLCommonHandler;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;
import net.minecraftforge.fml.common.registry.ForgeRegistries;

@Mod(modid = FluidMix.MODID, name = "FluidMix", version = "1.0.0", acceptedMinecraftVersions = "[1.12.2]")
public class FluidMix {
    public static final String MODID = "fluidmix";

    static {
        FluidRegistry.enableUniversalBucket();   // Forge: before the mods' pre-initialisation, so in <clinit>
    }

    @Mod.Instance(MODID)
    public static FluidMix instance;

    private static File out;
    private static int serverTicks;
    private static Fluid jfluid;
    private static FluidTank tank;

    static synchronized void log(String line) {
        try (FileWriter w = new FileWriter(out, true)) {
            w.write(line + "\n");
        } catch (Exception e) {
            // nothing to do
        }
    }

    static void check(boolean ok, String what, String details) {
        log((ok ? "ok " : "bad ") + what + (ok ? "" : " " + details));
    }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        out = new File(e.getModConfigurationDirectory(), "fluidmix.txt");
        out.delete();
        jfluid = new Fluid("jfluid", new ResourceLocation("minecraft", "blocks/water_still"),
                           new ResourceLocation("minecraft", "blocks/water_flow")).setDensity(1500).setTemperature(350);
        FluidRegistry.registerFluid(jfluid);
        FluidRegistry.addBucketForFluid(jfluid);
        MinecraftForge.EVENT_BUS.register(this);
    }

    /* (e) a colour handler on a vanilla block and item: BlockColors' and ItemColors' maps hold one handler each, so
     *  this one replaces vanilla's - the lily pad's and the leather boots' (the Lua mod reads them back) */
    @SubscribeEvent
    public void blockColors(net.minecraftforge.client.event.ColorHandlerEvent.Block e) {
        e.getBlockColors().registerBlockColorHandler((state, w, pos, tint) -> tint == 0 ? 0x123456 : -1,
                                                     net.minecraft.init.Blocks.WATERLILY);
    }

    @SubscribeEvent
    public void itemColors(net.minecraftforge.client.event.ColorHandlerEvent.Item e) {
        e.getItemColors().registerItemColorHandler((stack, tint) -> tint == 0 ? 0x0A0B0C : -1, net.minecraft.init.Items.LEATHER_BOOTS);
    }

    /* (a) every FluidEvent: this mod's tank's and the Lua mod's (its tank is a Lua object: null here) */
    @SubscribeEvent
    public void fluid(FluidEvent e) {
        String kind; int amount; Object t;
        if (e instanceof FluidEvent.FluidFillingEvent) {
            kind = "filling"; amount = ((FluidEvent.FluidFillingEvent) e).getAmount(); t = ((FluidEvent.FluidFillingEvent) e).getTank();
        } else if (e instanceof FluidEvent.FluidDrainingEvent) {
            kind = "draining"; amount = ((FluidEvent.FluidDrainingEvent) e).getAmount(); t = ((FluidEvent.FluidDrainingEvent) e).getTank();
        } else {
            return;
        }
        FluidStack fs = e.getFluid();
        BlockPos p = e.getPos();
        log("heard " + kind + " " + (fs == null ? "-" : fs.getFluid().getName()) + " " + (fs == null ? 0 : fs.amount) + " "
            + amount + " " + p.getX() + " " + p.getY() + " " + p.getZ() + " " + (t == null ? "null" : t == tank ? "java" : "other")
            + (fs != null && fs.tag != null ? " tag=" + fs.tag.getString("mark") : "")
            + " world=" + (e.getWorld() != null && !e.getWorld().isRemote ? e.getWorld().provider.getDimension() : -1));
    }

    @SubscribeEvent
    public void serverTick(TickEvent.ServerTickEvent e) {
        if (e.phase != TickEvent.Phase.END) return;
        serverTicks++;
        World w = FMLCommonHandler.instance().getMinecraftServerInstance().getWorld(0);
        if (serverTicks == 30 && w != null) {
            try {
                checks(w);
            } catch (Throwable t) {
                log("bad exception " + t);
                t.printStackTrace();
            }
        }
        if (serverTicks == 60) log("done");
    }

    private static void checks(World w) {
        // (e) vanilla's own ItemColors handlers (ItemColors.init) in the map a Forge mod reads: undyed leather's brown,
        // untinted layers -1, and the boots this mod took over answering with its own colour
        net.minecraft.client.renderer.color.ItemColors ic = net.minecraft.client.Minecraft.getMinecraft().getItemColors();
        int leather = ic.colorMultiplier(new ItemStack(net.minecraft.init.Items.LEATHER_CHESTPLATE), 0);
        int layer1 = ic.colorMultiplier(new ItemStack(net.minecraft.init.Items.LEATHER_CHESTPLATE), 1);
        int boots = ic.colorMultiplier(new ItemStack(net.minecraft.init.Items.LEATHER_BOOTS), 0);
        int potion = ic.colorMultiplier(new ItemStack(net.minecraft.init.Items.POTIONITEM), 0);
        check(leather == 10511680, "e.vanillaLeather", String.valueOf(leather));
        check(layer1 == -1, "e.vanillaUntinted", String.valueOf(layer1));
        check(boots == 0x0A0B0C, "e.overrideBoots", String.valueOf(boots));
        check(potion == 0xF800F8, "e.vanillaPotion", String.valueOf(potion));
        // (c) the Lua mod's fluid, from Java
        Fluid lfluid = FluidRegistry.getFluid("lfluid");
        check(lfluid != null, "c.getFluid", "FluidRegistry.getFluid(\"lfluid\") is null");
        if (lfluid != null) {
            check(lfluid.getDensity() == 1200 && lfluid.getTemperature() == 320 && lfluid.getLuminosity() == 6,
                  "c.properties", lfluid.getDensity() + " " + lfluid.getTemperature() + " " + lfluid.getLuminosity());
            check(FluidRegistry.isFluidRegistered("lfluid") && FluidRegistry.getBucketFluids().contains(lfluid), "c.bucketFluid",
                  "registered " + FluidRegistry.isFluidRegistered("lfluid") + " bucket " + FluidRegistry.getBucketFluids().contains(lfluid));
            String owner = FluidRegistry.getDefaultFluidName(lfluid);
            check("fluidmixlua:lfluid".equals(owner), "c.owner", String.valueOf(owner));
            ItemStack b = FluidUtil.getFilledBucket(new FluidStack(lfluid, Fluid.BUCKET_VOLUME));
            FluidStack in = b.isEmpty() ? null : FluidUtil.getFluidContained(b);
            check(in != null && in.getFluid() == lfluid && in.amount == 1000, "c.getFluidContained",
                  b.isEmpty() ? "no filled bucket" : String.valueOf(in));
            FluidTank jt = new FluidTank(4000);
            int n = jt.fill(new FluidStack(lfluid, 2500), true);
            check(n == 2500 && jt.getFluid() != null && jt.getFluid().getFluid() == lfluid, "c.tank", n + " " + jt.getFluid());
            NBTTagCompound tt = jt.writeToNBT(new NBTTagCompound());
            check("lfluid".equals(tt.getString("FluidName")) && tt.getInteger("Amount") == 2500, "c.tankNBT", tt.toString());
        }

        // (b) the one universal bucket
        Item ub = ForgeModContainer.getInstance().universalBucket;
        Item reg = ForgeRegistries.ITEMS.getValue(new ResourceLocation("forge", "bucketfilled"));
        check(FluidRegistry.isUniversalBucketEnabled(), "b.enabled", "isUniversalBucketEnabled false");
        check(ub instanceof UniversalBucket, "b.instance", String.valueOf(ub));
        check(ub != null && reg == ub, "b.registry", "ForgeRegistries.ITEMS forge:bucketfilled " + reg + " vs universalBucket " + ub);
        int count = 0;
        StringBuilder names = new StringBuilder();
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection()) {
            ResourceLocation rl = it.getRegistryName();
            if (it instanceof UniversalBucket || (rl != null && rl.getPath().equalsIgnoreCase("bucketfilled"))) {
                count++;
                names.append(' ').append(rl);
            }
        }
        check(count == 1, "b.one", count + names.toString());
        if (ub != null) {
            ResourceLocation rl = Item.REGISTRY.getNameForObject(ub);
            check(rl != null && rl.toString().equals("forge:bucketfilled") && Item.getIdFromItem(ub) > 0, "b.name",
                  rl + " id " + Item.getIdFromItem(ub));
            NBTTagCompound saved = new ItemStack(ub).writeToNBT(new NBTTagCompound());
            check("forge:bucketfilled".equals(saved.getString("id")), "b.saved", saved.toString());
            for (String name : new String[] {"jfluid", "lfluid"}) {
                Fluid f = FluidRegistry.getFluid(name);
                if (f == null) { check(false, "b.fill." + name, "no fluid"); continue; }
                ItemStack empty = new ItemStack(ub);
                IFluidHandlerItem h = FluidUtil.getFluidHandler(empty);
                int n = h == null ? -1 : h.fill(new FluidStack(f, 1000), true);
                ItemStack full = h == null ? ItemStack.EMPTY : h.getContainer();
                FluidStack in = full.isEmpty() ? null : FluidUtil.getFluidContained(full);
                check(n == 1000 && in != null && in.getFluid() == f && full.getItem() == ub, "b.fill." + name,
                      n + " " + in + " " + full.getItem());
                ItemStack filled = FluidUtil.getFilledBucket(new FluidStack(f, 1000));
                check(!filled.isEmpty() && filled.getItem() == ub, "b.filledBucket." + name, String.valueOf(filled));
            }
        }

        // (a) this mod's tank, tied to a tile entity: FluidTank posts FluidFillingEvent / FluidDrainingEvent
        TileEntity te = new TileEntity() {};
        te.setWorld(w);
        te.setPos(new BlockPos(10, 70, 10));
        tank = new FluidTank(4000);
        tank.setTileEntity(te);
        NBTTagCompound tag = new NBTTagCompound();
        tag.setString("mark", "javatag");
        tank.fill(new FluidStack(jfluid, 1000, tag), true);
        tank.drain(300, true);
        log("tank done");
    }
}
