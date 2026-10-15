/* LuaRegTest - a Forge mod registering one of each of the registries the Lua mods fill too (src/mods_reg.c): a potion,
 * an enchantment, a biome, a villager profession and a sound event. Run beside the coppermagic example mod
 * (docs/examples/mods/coppermagic), it checks what the layer's Registrar promises: the Lua mod's entries are in
 * Forge's registries under their names at the numbers the engine holds them by, and this mod's own take the numbers
 * after them, so no two share one. It writes config/luaregtest.txt, a PASS or FAIL line a check. */
package com.example.luaregtest;

import java.io.File;
import java.io.FileWriter;

import net.minecraft.enchantment.Enchantment;
import net.minecraft.enchantment.EnumEnchantmentType;
import net.minecraft.inventory.EntityEquipmentSlot;
import net.minecraft.potion.Potion;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.SoundEvent;
import net.minecraft.world.biome.Biome;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.RegistryEvent;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPostInitializationEvent;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.registry.ForgeRegistries;
import net.minecraftforge.fml.common.registry.VillagerRegistry;

@Mod(modid = LuaRegTest.MODID, name = "LuaRegTest", version = "1.0.0")
public class LuaRegTest {
    public static final String MODID = "luaregtest";
    private static File out;

    static final class StaticPotion extends Potion {
        StaticPotion() { super(false, 0x3366FF); setPotionName("effect.luaregtest.static"); }
    }

    static final class Insulated extends Enchantment {
        Insulated() { super(Rarity.UNCOMMON, EnumEnchantmentType.ARMOR, new EntityEquipmentSlot[] {EntityEquipmentSlot.CHEST}); setName("luaregtest.insulated"); }
    }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        out = new File(e.getModConfigurationDirectory(), "luaregtest.txt");
        out.delete();
        MinecraftForge.EVENT_BUS.register(this);
    }

    @SubscribeEvent
    public void potions(RegistryEvent.Register<Potion> e) { e.getRegistry().register(new StaticPotion().setRegistryName(MODID, "static")); }

    @SubscribeEvent
    public void enchantments(RegistryEvent.Register<Enchantment> e) { e.getRegistry().register(new Insulated().setRegistryName(MODID, "insulated")); }

    @SubscribeEvent
    public void biomes(RegistryEvent.Register<Biome> e) {
        e.getRegistry().register(new Biome(new Biome.BiomeProperties("Static Plains").setTemperature(0.6F)) {}.setRegistryName(MODID, "static_plains"));
    }

    @SubscribeEvent
    public void sounds(RegistryEvent.Register<SoundEvent> e) {
        ResourceLocation rl = new ResourceLocation(MODID, "hum");
        e.getRegistry().register(new SoundEvent(rl).setRegistryName(rl));
    }

    @SubscribeEvent
    public void professions(RegistryEvent.Register<VillagerRegistry.VillagerProfession> e) {
        VillagerRegistry.VillagerProfession p = new VillagerRegistry.VillagerProfession(MODID + ":lineman",
            "minecraft:textures/entity/villager/smith.png", "minecraft:textures/entity/zombie_villager/zombie_smith.png");
        new VillagerRegistry.VillagerCareer(p, "lineman");
        e.getRegistry().register(p);
    }

    @Mod.EventHandler
    public void postInit(FMLPostInitializationEvent e) {
        Potion lua = Potion.getPotionFromResourceLocation("coppermagic:galvanized");
        Potion own = Potion.getPotionFromResourceLocation(MODID + ":static");
        check("the Lua potion is in Forge's registry at the engine's number", lua != null && Potion.getIdFromPotion(lua) == 0,
              "id " + (lua == null ? "none" : Potion.getIdFromPotion(lua)));
        check("this mod's potion takes another", own != null && Potion.getIdFromPotion(own) == 28, "id " + (own == null ? "none" : Potion.getIdFromPotion(own)));
        Enchantment le = Enchantment.getEnchantmentByLocation("coppermagic:conductive"), oe = Enchantment.getEnchantmentByLocation(MODID + ":insulated");
        check("the Lua enchantment at 11", le != null && Enchantment.getEnchantmentID(le) == 11, "id " + (le == null ? "none" : Enchantment.getEnchantmentID(le)));
        check("this mod's enchantment at 12", oe != null && Enchantment.getEnchantmentID(oe) == 12, "id " + (oe == null ? "none" : Enchantment.getEnchantmentID(oe)));
        Biome lb = ForgeRegistries.BIOMES.getValue(new ResourceLocation("coppermagic:copper_grove"));
        Biome ob = ForgeRegistries.BIOMES.getValue(new ResourceLocation(MODID, "static_plains"));
        check("the Lua biome at 40", lb != null && Biome.getIdForBiome(lb) == 40, "id " + (lb == null ? "none" : Biome.getIdForBiome(lb)));
        check("this mod's biome at 41", ob != null && Biome.getIdForBiome(ob) == 41, "id " + (ob == null ? "none" : Biome.getIdForBiome(ob)));
        VillagerRegistry.VillagerProfession lp = ForgeRegistries.VILLAGER_PROFESSIONS.getValue(new ResourceLocation("coppermagic:coppersmith"));
        VillagerRegistry.VillagerProfession op = ForgeRegistries.VILLAGER_PROFESSIONS.getValue(new ResourceLocation(MODID, "lineman"));
        check("the Lua profession at 6", lp != null && VillagerRegistry.getId(lp) == 6, "id " + (lp == null ? "none" : VillagerRegistry.getId(lp)));
        check("this mod's profession at 7", op != null && VillagerRegistry.getId(op) == 7, "id " + (op == null ? "none" : VillagerRegistry.getId(op)));
        check("the Lua sound event", ForgeRegistries.SOUND_EVENTS.containsKey(new ResourceLocation("coppermagic:zap")), "");
        check("the Lua potion type", ForgeRegistries.POTION_TYPES.containsKey(new ResourceLocation("coppermagic:galvanized")), "");
    }

    private static synchronized void check(String what, boolean ok, String detail) {
        try (FileWriter w = new FileWriter(out, true)) {
            w.write((ok ? "PASS " : "FAIL ") + what + (detail.isEmpty() ? "" : " (" + detail + ")") + "\n");
        } catch (Exception ex) {
            /* nowhere to say it */
        }
    }
}
