/* RegTest - a Forge mod written against the real API, the acceptance test for the registries a Forge mod adds past
 * blocks and items reaching the engine (docs/manual ch. 19; r4): its Enchantment in the enchanting table's, the
 * anvil's, /enchant's and combat's registry, its Potion in the world's potion numbering, RegistryEvent.MissingMappings
 * for potions and enchantments with the question that follows for what nobody answered, PotionBrewEvent.Pre and Post,
 * and a structure template's enchantment and potion numbers through the save's numbering.
 *
 * It writes config/regtest.txt, one line per thing seen. config/regtest-phase.txt says which registrations it makes:
 * phase 1 has regtest:old_sharp before regtest:keen and regtest:old_glow and regtest:lost_effect before regtest:glow,
 * phase 2 has only keen and glow - so their ids move down - and its MissingMappings handlers let old_sharp go and
 * remap old_glow to glow, leaving lost_effect for the player to be asked about. In phase 1 it fills a chest with a
 * book of keen II, a stick of old_sharp and a potion of glow and saves the chest as the template regtest:box; in phase
 * 2 it reads the chest and the template back and says whether each still holds keen and glow. */
package com.example.regtest;

import java.io.File;
import java.io.FileWriter;
import java.nio.file.Files;
import java.util.Collections;

import net.minecraft.enchantment.Enchantment;
import net.minecraft.enchantment.EnchantmentHelper;
import net.minecraft.enchantment.EnumEnchantmentType;
import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.EnumCreatureAttribute;
import net.minecraft.init.Blocks;
import net.minecraft.init.Items;
import net.minecraft.inventory.EntityEquipmentSlot;
import net.minecraft.item.ItemEnchantedBook;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.nbt.NBTTagList;
import net.minecraft.potion.Potion;
import net.minecraft.potion.PotionEffect;
import net.minecraft.potion.PotionUtils;
import net.minecraft.server.MinecraftServer;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.tileentity.TileEntityChest;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.WorldServer;
import net.minecraft.world.gen.structure.template.Template;
import net.minecraft.world.gen.structure.template.TemplateManager;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.RegistryEvent;
import net.minecraftforge.event.brewing.PotionBrewEvent;
import net.minecraftforge.fml.common.FMLCommonHandler;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;

@Mod(modid = RegTest.MODID, name = "RegTest", version = "1.0.0", acceptedMinecraftVersions = "[1.12.2]")
public class RegTest {
    public static final String MODID = "regtest";

    private static File out;
    private static int phase = 1;
    private static Enchantment keen, oldSharp;
    private static Potion glow, oldGlow, lostEffect;
    static final BlockPos CHEST = new BlockPos(0, 250, 0);

    static synchronized void log(String line) {
        try (FileWriter w = new FileWriter(out, true)) {
            w.write(line + "\n");
        } catch (Exception e) {
            // nothing to do
        }
    }

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        File dir = e.getModConfigurationDirectory();
        out = new File(dir, "regtest.txt");
        try {
            phase = Integer.parseInt(new String(Files.readAllBytes(new File(dir, "regtest-phase.txt").toPath())).trim());
        } catch (Exception ex) {
            phase = 1;
        }
        log("preinit phase=" + phase);
        MinecraftForge.EVENT_BUS.register(this);
    }

    /** keen: a weapon's, three levels, half again its level against the undead, and it says when it hits */
    static class Keen extends Enchantment {
        Keen() {
            super(Rarity.COMMON, EnumEnchantmentType.WEAPON, new EntityEquipmentSlot[] {EntityEquipmentSlot.MAINHAND});
            setName("regtest.keen");
        }
        @Override public int getMaxLevel() { return 3; }
        @Override public int getMinEnchantability(int level) { return 1 + (level - 1) * 10; }
        @Override public int getMaxEnchantability(int level) { return getMinEnchantability(level) + 20; }
        @Override public float calcDamageByCreature(int level, EnumCreatureAttribute attr) {
            return attr == EnumCreatureAttribute.UNDEAD ? level * 1.5F : 0.0F;
        }
        @Override public void onEntityDamaged(EntityLivingBase user, Entity target, int level) {
            log("keen hit " + (target == null ? "null" : target.getClass().getSimpleName()) + " level=" + level
                + " server=" + !user.world.isRemote);
        }
        @Override protected boolean canApplyTogether(Enchantment other) {
            return super.canApplyTogether(other) && other != net.minecraft.init.Enchantments.SHARPNESS;
        }
    }

    static class Plain extends Potion {
        Plain(boolean bad, int color, String name) { super(bad, color); setPotionName("effect.regtest." + name); }
    }

    @SubscribeEvent
    public void enchantments(RegistryEvent.Register<Enchantment> e) {
        if (phase == 1) {
            oldSharp = new Enchantment(Enchantment.Rarity.RARE, EnumEnchantmentType.WEAPON,
                                       new EntityEquipmentSlot[] {EntityEquipmentSlot.MAINHAND}) {}.setName("regtest.old_sharp");
            e.getRegistry().register(oldSharp.setRegistryName(MODID, "old_sharp"));
        }
        keen = new Keen();
        e.getRegistry().register(keen.setRegistryName(MODID, "keen"));
    }

    @SubscribeEvent
    public void potions(RegistryEvent.Register<Potion> e) {
        if (phase == 1) {
            oldGlow = new Plain(false, 0xFFEE00, "old_glow");
            e.getRegistry().register(oldGlow.setRegistryName(MODID, "old_glow"));
            lostEffect = new Plain(true, 0x220022, "lost_effect");
            e.getRegistry().register(lostEffect.setRegistryName(MODID, "lost_effect"));
        }
        glow = new Plain(false, 0xFFFF88, "glow");
        e.getRegistry().register(glow.setRegistryName(MODID, "glow"));
    }

    @SubscribeEvent
    public void missingEnchantments(RegistryEvent.MissingMappings<Enchantment> e) {
        for (RegistryEvent.MissingMappings.Mapping<Enchantment> m : e.getMappings()) {
            log("missing enchantment " + m.key + " id=" + m.id);
            if (m.key.getPath().equals("old_sharp")) m.ignore();
        }
    }

    @SubscribeEvent
    public void missingPotions(RegistryEvent.MissingMappings<Potion> e) {
        for (RegistryEvent.MissingMappings.Mapping<Potion> m : e.getMappings()) {
            log("missing potion " + m.key + " id=" + m.id);
            if (m.key.getPath().equals("old_glow")) m.remap(glow);
        }
    }

    @SubscribeEvent
    public void brewPre(PotionBrewEvent.Pre e) {
        log("brew pre " + e.getItem(3).getItem().getRegistryName() + " length=" + e.getLength());
    }

    @SubscribeEvent
    public void brewPost(PotionBrewEvent.Post e) {
        log("brew post " + e.getItem(0).getItem().getRegistryName());
        e.setItem(0, new ItemStack(Items.DIAMOND));
    }

    private static int serverTicks;

    @SubscribeEvent
    public void serverTick(TickEvent.ServerTickEvent e) {
        if (e.phase != TickEvent.Phase.END || ++serverTicks != 100) return;
        MinecraftServer server = FMLCommonHandler.instance().getMinecraftServerInstance();
        WorldServer w = server == null ? null : server.getWorld(0);
        if (w == null) return;
        log("ids keen=" + Enchantment.getEnchantmentID(keen) + (oldSharp != null ? " old_sharp=" + Enchantment.getEnchantmentID(oldSharp) : "")
            + " glow=" + Potion.getIdFromPotion(glow) + (oldGlow != null ? " old_glow=" + Potion.getIdFromPotion(oldGlow) : ""));
        TemplateManager tm = w.getStructureTemplateManager();
        ResourceLocation box = new ResourceLocation(MODID, "box");
        if (phase == 1) {
            w.setBlockState(CHEST, Blocks.CHEST.getDefaultState());
            TileEntity te = w.getTileEntity(CHEST);
            if (!(te instanceof TileEntityChest)) { log("no chest"); return; }
            TileEntityChest chest = (TileEntityChest) te;
            ItemStack book = new ItemStack(Items.ENCHANTED_BOOK);
            ItemEnchantedBook.addEnchantment(book, new net.minecraft.enchantment.EnchantmentData(keen, 2));
            ItemStack stick = new ItemStack(Items.STICK);
            stick.addEnchantment(oldSharp, 1);
            ItemStack potion = new ItemStack(Items.POTIONITEM);
            PotionUtils.appendEffects(potion, Collections.singletonList(new PotionEffect(glow, 600, 1)));
            chest.setInventorySlotContents(0, book);
            chest.setInventorySlotContents(1, stick);
            chest.setInventorySlotContents(2, potion);
            Template t = tm.getTemplate(server, box);
            t.takeBlocksFromWorld(w, CHEST, new BlockPos(1, 1, 1), false, Blocks.STRUCTURE_VOID);
            log("template written=" + tm.writeTemplate(server, box));
        } else {
            TileEntity te = w.getTileEntity(CHEST);
            if (te instanceof TileEntityChest) report("chest", (TileEntityChest) te);
            else log("chest gone");
            Template t = tm.get(server, box);
            if (t == null) { log("template missing"); return; }
            // the template's chest, placed beside the old one
            BlockPos at = CHEST.add(2, 0, 0);
            t.addBlocksToWorld(w, at, new net.minecraft.world.gen.structure.template.PlacementSettings());
            TileEntity placed = w.getTileEntity(at);
            if (placed instanceof TileEntityChest) report("template", (TileEntityChest) placed);
            else log("template chest not placed");
        }
    }

    private static void report(String what, TileEntityChest c) {
        ItemStack book = c.getStackInSlot(0), stick = c.getStackInSlot(1), potion = c.getStackInSlot(2);
        NBTTagList stored = ItemEnchantedBook.getEnchantments(book);
        int bookId = stored.tagCount() > 0 ? stored.getCompoundTagAt(0).getShort("id") : -999;
        log(what + " book id=" + bookId + " keen=" + (bookId == Enchantment.getEnchantmentID(keen))
            + " level=" + EnchantmentHelper.getEnchantments(book).getOrDefault(keen, 0));
        int known = 0;
        for (Enchantment k : EnchantmentHelper.getEnchantments(stick).keySet()) if (k != null) known++;
        log(what + " stick enchantments=" + EnchantmentHelper.getEnchantments(stick).size() + " known=" + known);
        java.util.List<PotionEffect> fx = PotionUtils.getEffectsFromStack(potion);
        log(what + " potion effects=" + fx.size() + (fx.isEmpty() ? "" : " glow=" + (fx.get(0).getPotion() == glow)));
    }
}
