/* Coppercraft - the Forge half of the pair of example mods (the other is docs/examples/mods/coppercraft, in Lua).
 *
 * Unlike hellomod, which deliberately touches no net.minecraft class, this one is an ordinary Forge 1.12.2 mod:
 * it registers items, a block, an entity, a dimension and a GUI handler, through the same RegistryEvent.Register
 * and DimensionManager calls a released mod uses. It is written against the real Forge API, not against what the
 * layer happens to have, so that it is a fair test of the layer rather than a mod shaped around the layer's gaps.
 *
 * It builds against the full shim (make -C java full full-mods, docs/manual ch. 19) and is the acceptance test for
 * the bridge: every one of its features works in the game - the ore and its drop, the wand, the golem with its
 * attributes, skin and rain damage, the Copper Flats and travel there and back, the Copper Forge screen, and the
 * farmer villager's copper trade.
 */
package com.example.coppercraft;

import net.minecraft.block.Block;
import net.minecraft.item.Item;
import net.minecraft.item.ItemBlock;
import net.minecraft.util.ResourceLocation;
import net.minecraftforge.common.DimensionManager;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.SidedProxy;
import net.minecraftforge.fml.common.event.FMLInitializationEvent;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.network.NetworkRegistry;
import net.minecraftforge.fml.common.registry.EntityRegistry;
import net.minecraftforge.fml.common.registry.GameRegistry;
import net.minecraft.world.DimensionType;
import net.minecraftforge.event.RegistryEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.Mod.EventBusSubscriber;

import org.apache.logging.log4j.Logger;

@Mod(modid = Coppercraft.MODID, name = "Coppercraft", version = "1.0.0")
public class Coppercraft {
    public static final String MODID = "coppercraft";

    /* the ids the mod asks for; DimensionManager hands back the one it actually got */
    public static final int DIM_ID = 7;
    public static final int GUI_FORGE = 0;

    public static DimensionType copperFlats;
    public static Logger log;

    @Mod.Instance(MODID)
    public static Coppercraft instance;

    @SidedProxy(clientSide = "com.example.coppercraft.ClientProxy", serverSide = "com.example.coppercraft.ServerProxy")
    public static CommonProxy proxy;

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        log = e.getModLog();
        /* EntityRegistry.registerModEntity: the mob goes into EntityList beside the vanilla ones, with a tracking
         * range and update frequency of its own, and a spawn egg in the mod's colours. */
        EntityRegistry.registerModEntity(new ResourceLocation(MODID, "copper_golem"), EntityCopperGolem.class,
                                         "copper_golem", 1, this, 64, 3, true, 0xB87333, 0x4E9A70);
        /* DimensionManager: a DimensionType naming the provider, then the id that type is registered under. */
        copperFlats = DimensionType.register("copper_flats", "_copper", DIM_ID,
                                             WorldProviderCopperFlats.class, false);
        DimensionManager.registerDimension(DIM_ID, copperFlats);
        /* the Copper Islands: a dimension with a chunk generator of the mod's own (CopperIslands) */
        CopperIslands.type = DimensionType.register("copper_islands", "_copper_islands", CopperIslands.DIM_ID,
                                                    CopperIslands.Provider.class, false);
        DimensionManager.registerDimension(CopperIslands.DIM_ID, CopperIslands.type);
        NetworkRegistry.INSTANCE.registerGuiHandler(this, new GuiHandler());
        /* the copper beacon's tile entity, and the channel its ping travels on (CopperBeacon, CopperClient) */
        GameRegistry.registerTileEntity(CopperBeacon.Tile.class, new ResourceLocation(MODID, "copper_beacon"));
        CopperClient.registerMessages();
        proxy.preInit();
        log.info("coppercraft: entity, dimension {} and GUI handler registered", DIM_ID);
    }

    /* FMLServerStartingEvent: where a mod gives the server its commands */
    @Mod.EventHandler
    public void serverStarting(net.minecraftforge.fml.common.event.FMLServerStartingEvent e) {
        e.registerServerCommand(new CopperIslands.Command());
    }

    @Mod.EventHandler
    public void init(FMLInitializationEvent e) {
        MinecraftForge.EVENT_BUS.register(this);
        /* VillagerRegistry: a trade added to one of vanilla's careers - a farmer's first level also buys copper
         * ingots, after vanilla's own offers */
        net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerProfession farmer =
            net.minecraftforge.fml.common.registry.ForgeRegistries.VILLAGER_PROFESSIONS.getValue(new ResourceLocation("minecraft:farmer"));
        if (farmer != null)
            farmer.getCareer(0).addTrade(2, new net.minecraft.entity.passive.EntityVillager.EmeraldForItems(
                ModItems.COPPER_INGOT, new net.minecraft.entity.passive.EntityVillager.PriceInfo(6, 8)));
        proxy.init();
    }

    /* RegistryEvent.Register<T> is where 1.12 mods create their blocks and items: the objects are made here and
     * nowhere else, and Forge assigns the ids. */
    @EventBusSubscriber(modid = MODID)
    public static class Registration {
        @SubscribeEvent
        public static void blocks(RegistryEvent.Register<Block> e) {
            e.getRegistry().register(ModBlocks.COPPER_ORE);
            e.getRegistry().register(CopperBeacon.BLOCK);
        }

        @SubscribeEvent
        public static void items(RegistryEvent.Register<Item> e) {
            e.getRegistry().register(ModItems.COPPER_INGOT);
            e.getRegistry().register(ModItems.COPPER_WAND);
            e.getRegistry().register(new ItemBlock(ModBlocks.COPPER_ORE)
                    .setRegistryName(ModBlocks.COPPER_ORE.getRegistryName()));
            e.getRegistry().register(new ItemBlock(CopperBeacon.BLOCK)
                    .setRegistryName(CopperBeacon.BLOCK.getRegistryName()));
        }
    }
}
