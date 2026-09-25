/* HelloMod - the example (and test) mod for SlopCraft's Forge compatibility layer.
 *
 * WHAT IT IS FOR. Proving that a Forge mod jar is found, constructed and driven through FML's lifecycle. That is
 * the whole purpose, and it is the whole of what the layer can do today: the net.minecraft API a real mod calls
 * is not connected to the engine, so a mod that registers a block or an item loads, runs and changes nothing in
 * the game. There is therefore deliberately nothing here to see in the world - the evidence is in the log.
 *
 * Deliberately written the way a real Forge 1.12.2 mod is - @Mod, @Mod.Instance, @SidedProxy, @Mod.EventHandler,
 * @SubscribeEvent, mcmod.info - but touching no net.minecraft class, because the API shim has none that work yet.
 * Each callback logs its own name through FML's per-mod logger, which comes out of the client as
 * "[hellomod/INFO] ...", and records itself in a system property so tests/test_forge.c can check the order. */
package com.example.hello;

import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.SidedProxy;
import net.minecraftforge.fml.common.event.FMLInitializationEvent;
import net.minecraftforge.fml.common.event.FMLLoadCompleteEvent;
import net.minecraftforge.fml.common.event.FMLPostInitializationEvent;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.registries.RegistryEvent;

import org.apache.logging.log4j.Logger;

import java.io.File;
import java.io.FileOutputStream;

@Mod(modid = HelloMod.MODID, name = "Hello Mod", version = "1.0.0")
public class HelloMod {
    public static final String MODID = "hellomod";

    @Mod.Instance(MODID)
    public static HelloMod instance;

    @SidedProxy(clientSide = "com.example.hello.ClientProxy", serverSide = "com.example.hello.ServerProxy")
    public static CommonProxy proxy;

    private static File configDir;
    private static Logger log;

    private static void mark(String stage) {
        String s = System.getProperty("hellomod.stages", "");
        System.setProperty("hellomod.stages", s.isEmpty() ? stage : s + "," + stage);
        if (log != null) log.info("lifecycle: {}", stage);
    }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        log = e.getModLog();
        mark("preInit");
        log.info("Hello from {} v{}, config would go in {}", e.getModMetadata().name,
                e.getModMetadata().version, e.getSuggestedConfigurationFile().getName());
        if (instance != this) throw new IllegalStateException("@Mod.Instance was not injected");
        if (proxy == null) throw new IllegalStateException("@SidedProxy was not injected");
        mark("proxy=" + proxy.side());
        configDir = e.getModConfigurationDirectory();
        MinecraftForge.EVENT_BUS.register(this);
    }

    @Mod.EventHandler
    public void init(FMLInitializationEvent e) { mark("init"); }

    @Mod.EventHandler
    public void postInit(FMLPostInitializationEvent e) { mark("postInit"); }

    @Mod.EventHandler
    public void loadComplete(FMLLoadCompleteEvent e) {
        mark("loadComplete");
        /* What the test reads back: proof that the mod ran, in order, and could touch the file system through the
         * directory FML handed it. */
        try (FileOutputStream out = new FileOutputStream(new File(configDir, "hellomod-stages.txt"))) {
            out.write(System.getProperty("hellomod.stages", "").getBytes("UTF-8"));
        } catch (Exception ex) {
            throw new RuntimeException(ex);
        }
        log.info("every FML callback arrived, in order: {}", System.getProperty("hellomod.stages", ""));
        log.info("that is all this mod does - the Forge layer cannot yet change the game itself");
    }

    @SubscribeEvent
    public void onNewRegistry(RegistryEvent.NewRegistry e) { mark("newRegistry"); }
}
