/* FixTest - a Forge mod written against the real API, the acceptance test for the layer's data fixer bridge
 * (slopcraft.forge.DataFixers, src/forge/forge_ext.c, src/datafix.c; docs/manual ch. 19, "Data fixers"): a mod's
 * CompoundDataFixer.init and ModFixs fixes run by the engine as a world it saved at an older version loads.
 *
 * config/fixtest-phase.txt says the phase: in phase 1 the mod's data version is 1 and the joining player is given a
 * stick (tests/run.sh's /give); from phase 2 on its version is 2 and it has fixes of version 2 for CHUNK (marks the chunk), LEVEL, PLAYER and
 * ITEM_INSTANCE (a stick becomes a diamond). It writes config/fixtest.txt, one line per thing seen: a world saved in
 * phase 1 (ForgeDataVersion {fixtest: 1}) loaded in phase 2 has every fix run on it once, and loaded again in phase 3
 * (still version 2: phase 2 wrote ForgeDataVersion {fixtest: 2}) none. tests/run.sh forgefix drives it. */
package com.example.fixtest;

import java.io.File;
import java.io.FileWriter;
import java.nio.file.Files;

import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.init.Items;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.util.datafix.FixTypes;
import net.minecraft.util.datafix.IFixableData;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.common.util.CompoundDataFixer;
import net.minecraftforge.common.util.ModFixs;
import net.minecraftforge.fml.common.FMLCommonHandler;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.PlayerEvent;
import net.minecraftforge.event.world.ChunkDataEvent;

@Mod(modid = FixTest.MODID, name = "FixTest", version = "1.0.0", acceptedMinecraftVersions = "[1.12.2]")
public class FixTest {
    public static final String MODID = "fixtest";

    private static File out;
    private static int phase = 1;

    static synchronized void log(String line) {
        try (FileWriter w = new FileWriter(out, true)) {
            w.write(line + "\n");
        } catch (Exception e) {
            // nothing to do
        }
    }

    /** a fix of version 2 that logs what it was handed and lets fn change it */
    private abstract static class Fix implements IFixableData {
        @Override public int getFixVersion() { return 2; }
    }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        File dir = e.getModConfigurationDirectory();
        out = new File(dir, "fixtest.txt");
        try {
            phase = Integer.parseInt(new String(Files.readAllBytes(new File(dir, "fixtest-phase.txt").toPath())).trim());
        } catch (Exception ex) {
            phase = 1;
        }
        log("preinit phase=" + phase);
        CompoundDataFixer fixer = FMLCommonHandler.instance().getDataFixer();
        ModFixs fixs = fixer.init(MODID, phase == 1 ? 1 : 2);
        if (phase > 1) {
            fixs.registerFix(FixTypes.CHUNK, new Fix() {
                @Override public NBTTagCompound fixTagCompound(NBTTagCompound c) {
                    NBTTagCompound level = c.getCompoundTag("Level");
                    level.setBoolean("FixtestFixed", true);
                    log("phase " + phase + " chunk " + level.getInteger("xPos") + "," + level.getInteger("zPos"));
                    return c;
                }
            });
            fixs.registerFix(FixTypes.LEVEL, new Fix() {
                @Override public NBTTagCompound fixTagCompound(NBTTagCompound c) {
                    log("phase " + phase + " level " + c.getString("LevelName"));
                    return c;
                }
            });
            fixs.registerFix(FixTypes.PLAYER, new Fix() {
                @Override public NBTTagCompound fixTagCompound(NBTTagCompound c) {
                    log("phase " + phase + " player");
                    return c;
                }
            });
            fixs.registerFix(FixTypes.ITEM_INSTANCE, new Fix() {
                @Override public NBTTagCompound fixTagCompound(NBTTagCompound c) {
                    if ("minecraft:stick".equals(c.getString("id"))) {
                        c.setString("id", "minecraft:diamond");
                        log("phase " + phase + " item stick");
                    }
                    return c;
                }
            });
        }
        MinecraftForge.EVENT_BUS.register(this);
    }

    /** every chunk a run writes (from phase 2 on, with ForgeDataVersion {fixtest: 2}): one loaded again later must
     *  not meet the fix (tests/run.sh forgefix) */
    @SubscribeEvent
    public void chunkSaved(ChunkDataEvent.Save e) {
        if (phase > 1 && !e.getWorld().isRemote)
            log("phase " + phase + " saved " + e.getChunk().x + "," + e.getChunk().z);
    }

    @SubscribeEvent
    public void loggedIn(PlayerEvent.PlayerLoggedInEvent e) {
        EntityPlayer p = e.player;
        if (phase == 1) return;   // the test's --exec gives the player its sticks in phase 1
        int diamonds = 0, sticks = 0;
        for (ItemStack s : p.inventory.mainInventory) {
            if (s.getItem() == Items.DIAMOND) diamonds += s.getCount();
            if (s.getItem() == Items.STICK) sticks += s.getCount();
        }
        log("phase " + phase + " inventory diamonds=" + diamonds + " sticks=" + sticks);
    }
}
