package com.example.coretest;

import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLInitializationEvent;

import org.apache.logging.log4j.LogManager;

@Mod(modid = "coretest", name = "Coremod Test", version = "1.0.0")
public class CoreTest {
    /** false as written; the coremod's transformer makes it true */
    static boolean patched() { return false; }

    @Mod.EventHandler
    public void init(FMLInitializationEvent e) {
        LogManager.getLogger("coretest").info("coretest: patched() = " + patched() + ", the transformer saw "
                + Transformer.vanillaSeen + " net.minecraft classes, plugin data injected: " + CorePlugin.injected);
    }
}
