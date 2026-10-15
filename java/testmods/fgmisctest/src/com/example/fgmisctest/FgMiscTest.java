/* FgMiscTest - a Forge mod written against the real API, the acceptance test for the layer's FML plumbing (docs/manual
 * ch. 19, "What a Forge mod can do"): ChunkDataEvent and chunk capabilities, RegistryEvent.MissingMappings,
 * BabyEntitySpawnEvent's child, Item.getEntityLifespan, the REACH_DISTANCE attribute, GameSettings, LWJGL's input
 * queues, and a mod's own advancement trigger across /reload.
 *
 * It writes config/fgmisctest.txt, one line per thing seen. config/fgmisctest-phase.txt says which registrations it
 * makes: phase 1 has fgmisctest:old_block and fgmisctest:old_item, phase 2 renamed them new_block and new_item - its
 * MissingMappings handlers remap the old names to the new ones, so a world saved in phase 1 opens in phase 2 with the
 * new ones where the old were (a renamed block takes its old id, as Forge's registry gives it). */
package com.example.fgmisctest;

import java.io.File;
import java.io.FileWriter;
import java.nio.file.Files;
import java.util.UUID;

import net.minecraft.advancements.CriteriaTriggers;
import net.minecraft.block.Block;
import net.minecraft.block.material.Material;
import net.minecraft.client.Minecraft;
import net.minecraft.client.settings.GameSettings;
import net.minecraft.creativetab.CreativeTabs;
import net.minecraft.entity.ai.attributes.AttributeModifier;
import net.minecraft.entity.ai.attributes.IAttributeInstance;
import net.minecraft.entity.passive.EntityCow;
import net.minecraft.entity.passive.EntityPig;
import net.minecraft.entity.passive.EntitySheep;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.item.Item;
import net.minecraft.item.ItemBlock;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTBase;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.nbt.NBTTagInt;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.ResourceLocation;
import net.minecraft.world.World;
import net.minecraft.world.chunk.Chunk;
import net.minecraftforge.client.event.MouseEvent;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.common.capabilities.Capability;
import net.minecraftforge.common.capabilities.CapabilityInject;
import net.minecraftforge.common.capabilities.CapabilityManager;
import net.minecraftforge.common.capabilities.ICapabilitySerializable;
import net.minecraftforge.event.AttachCapabilitiesEvent;
import net.minecraftforge.event.RegistryEvent;
import net.minecraftforge.event.entity.living.BabyEntitySpawnEvent;
import net.minecraftforge.event.entity.living.LivingEvent;
import net.minecraftforge.event.entity.player.AdvancementEvent;
import net.minecraftforge.event.entity.player.PlayerInteractEvent;
import net.minecraftforge.event.world.ChunkDataEvent;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.InputEvent;
import net.minecraftforge.fml.common.gameevent.PlayerEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;
import net.minecraftforge.fml.relauncher.ReflectionHelper;

@Mod(modid = FgMiscTest.MODID, name = "FgMiscTest", version = "1.0.0", acceptedMinecraftVersions = "[1.12.2]")
public class FgMiscTest {
    public static final String MODID = "fgmisctest";

    private static File out;
    private static int phase = 1;
    private static Block newBlock, oldBlock;
    private static Item newItem, oldItem;
    public static final JumpTrigger JUMPED = new JumpTrigger();

    @CapabilityInject(ChunkCounter.class)
    public static Capability<ChunkCounter> COUNTER;

    /** a chunk's own number: how many times it was loaded from disk */
    public static class ChunkCounter {
        public int loads;
    }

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
        out = new File(dir, "fgmisctest.txt");
        try {
            phase = Integer.parseInt(new String(Files.readAllBytes(new File(dir, "fgmisctest-phase.txt").toPath())).trim());
        } catch (Exception ex) {
            phase = 1;
        }
        log("preinit phase=" + phase);
        log(fingerprintSeen == null ? "fingerprint none" : fingerprintSeen);   // posted at construction, before the log's file is known
        CapabilityManager.INSTANCE.register(ChunkCounter.class, new Capability.IStorage<ChunkCounter>() {
            @Override public NBTBase writeNBT(Capability<ChunkCounter> c, ChunkCounter inst, EnumFacing side) { return new NBTTagInt(inst.loads); }
            @Override public void readNBT(Capability<ChunkCounter> c, ChunkCounter inst, EnumFacing side, NBTBase nbt) {
                inst.loads = nbt instanceof NBTTagInt ? ((NBTTagInt) nbt).getInt() : 0;
            }
        }, ChunkCounter::new);
        // a mod's own advancement trigger, as mods register theirs (CriteriaTriggers.register is private)
        try {
            java.lang.reflect.Method m = ReflectionHelper.findMethod(CriteriaTriggers.class, "register", "func_192118_a",
                                                                     net.minecraft.advancements.ICriterionTrigger.class);
            m.invoke(null, JUMPED);
            log("trigger registered");
        } catch (Throwable t) {
            log("trigger failed " + t);
        }
        MinecraftForge.EVENT_BUS.register(this);
    }

    /* ---- registries: phase 1's old block and item, the new ones always, and an item that lives two seconds ---- */

    @SubscribeEvent
    public void blocks(RegistryEvent.Register<Block> e) {
        if (phase == 1) {
            oldBlock = new Block(Material.ROCK).setRegistryName(MODID, "old_block").setTranslationKey("fgmisctest.old_block");
            e.getRegistry().register(oldBlock);
        } else {
            newBlock = new Block(Material.ROCK).setRegistryName(MODID, "new_block").setTranslationKey("fgmisctest.new_block")
                                               .setCreativeTab(CreativeTabs.BUILDING_BLOCKS);
            e.getRegistry().register(newBlock);
        }
    }

    @SubscribeEvent
    public void items(RegistryEvent.Register<Item> e) {
        e.getRegistry().register(new Item() {
            @Override public int getEntityLifespan(ItemStack stack, World world) { return 40; }
        }.setRegistryName(MODID, "ephemeral").setTranslationKey("fgmisctest.ephemeral"));
        if (phase == 1) {
            e.getRegistry().register(new ItemBlock(oldBlock).setRegistryName(oldBlock.getRegistryName()));
            oldItem = new Item().setRegistryName(MODID, "old_item").setTranslationKey("fgmisctest.old_item");
            e.getRegistry().register(oldItem);
        } else {
            e.getRegistry().register(new ItemBlock(newBlock).setRegistryName(newBlock.getRegistryName()));
            newItem = new Item().setRegistryName(MODID, "new_item").setTranslationKey("fgmisctest.new_item");
            e.getRegistry().register(newItem);
        }
    }

    @SubscribeEvent
    public void missingBlocks(RegistryEvent.MissingMappings<Block> e) {
        for (RegistryEvent.MissingMappings.Mapping<Block> m : e.getMappings()) {
            log("missing block " + m.key + " id=" + m.id);
            if (m.key.getPath().equals("old_block")) m.remap(newBlock);
            else m.ignore();
        }
    }

    @SubscribeEvent
    public void missingItems(RegistryEvent.MissingMappings<Item> e) {
        for (RegistryEvent.MissingMappings.Mapping<Item> m : e.getMappings()) {
            log("missing item " + m.key);
            if (m.key.getPath().equals("old_item")) m.remap(newItem);
            else if (m.key.getPath().equals("old_block")) m.remap(Item.getItemFromBlock(newBlock));
        }
    }

    /* ---- chunks: what Save adds comes back to Load; a chunk's capability counts its loads ---- */

    private static int dataLogged, saveLogged;

    @SubscribeEvent
    public void chunkSave(ChunkDataEvent.Save e) {
        NBTTagCompound level = e.getData().getCompoundTag("Level");
        level.setInteger("FgMiscSaves", level.getInteger("FgMiscSaves") + 1);
        e.getData().setString("FgMiscRoot", "chunk " + e.getChunk().x + "," + e.getChunk().z);
        if (saveLogged++ < 3) log("chunkdata save " + e.getChunk().x + "," + e.getChunk().z + " level=" + level.hasKey("Sections"));
    }

    @SubscribeEvent
    public void chunkLoad(ChunkDataEvent.Load e) {
        Chunk c = e.getChunk();
        ChunkCounter n = c.getCapability(COUNTER, null);
        if (n != null) n.loads++;
        if (dataLogged++ < 3)
            log("chunkdata load " + c.x + "," + c.z + " saves=" + e.getData().getCompoundTag("Level").getInteger("FgMiscSaves")
                + " root=" + e.getData().getString("FgMiscRoot") + " loads=" + (n == null ? -1 : n.loads)
                + " same=" + (c == c.getWorld().getChunk(c.x, c.z)));
    }

    @SubscribeEvent
    public void chunkCaps(AttachCapabilitiesEvent<Chunk> e) {
        e.addCapability(new ResourceLocation(MODID, "counter"), new ICapabilitySerializable<NBTBase>() {
            final ChunkCounter inst = new ChunkCounter();
            @Override public boolean hasCapability(Capability<?> cap, EnumFacing f) { return cap == COUNTER; }
            @Override public <T> T getCapability(Capability<T> cap, EnumFacing f) { return cap == COUNTER ? COUNTER.cast(inst) : null; }
            @Override public NBTBase serializeNBT() { return COUNTER.writeNBT(inst, null); }
            @Override public void deserializeNBT(NBTBase nbt) { COUNTER.readNBT(inst, null, nbt); }
        });
    }

    /* ---- breeding: a cow's calf is a pig, sheep have no lambs ---- */

    @SubscribeEvent
    public void baby(BabyEntitySpawnEvent e) {
        log("baby " + e.getParentA().getClass().getSimpleName() + " child=" + (e.getChild() == null ? "none" : e.getChild().getClass().getSimpleName()));
        if (e.getParentA() instanceof EntityCow) e.setChild(new EntityPig(e.getParentA().world));
        if (e.getParentA() instanceof EntitySheep) e.setCanceled(true);
    }

    @SubscribeEvent
    public void joined(net.minecraftforge.event.entity.EntityJoinWorldEvent e) {
        if (!e.getWorld().isRemote && e.getEntity() instanceof net.minecraft.entity.EntityAgeable
            && ((net.minecraft.entity.EntityAgeable) e.getEntity()).isChild())
            log("child joined " + e.getEntity().getClass().getSimpleName());
    }

    /* ---- the ephemeral item expires at its own lifespan ---- */

    @SubscribeEvent
    public void expire(net.minecraftforge.event.entity.item.ItemExpireEvent e) {
        log("expire " + e.getEntityItem().getItem().getItem().getRegistryName() + " ticks=" + e.getEntityItem().ticksExisted
            + " lifespan=" + e.getEntityItem().lifespan);
    }

    /* ---- reach: three blocks more, and the blocks clicked ---- */

    private static final UUID REACH = UUID.fromString("6f3c9b0e-1a2b-4c3d-8e9f-0a1b2c3d4e5f");

    @SubscribeEvent
    public void login(PlayerEvent.PlayerLoggedInEvent e) {
        IAttributeInstance a = e.player.getEntityAttribute(EntityPlayer.REACH_DISTANCE);
        if (a.getModifier(REACH) == null) a.applyModifier(new AttributeModifier(REACH, "fgmisc reach", 3.0, 0));
        log("reach " + a.getAttributeValue() + " controller=" + (e.player instanceof EntityPlayerMP
            ? ((EntityPlayerMP) e.player).interactionManager.getBlockReachDistance() : -1));
    }

    /** the stubs the corpus reaches, on the server (StubCheck) */
    @SubscribeEvent
    public void playerTick(TickEvent.PlayerTickEvent e) {
        if (e.phase == TickEvent.Phase.END && e.player instanceof EntityPlayerMP && e.player.ticksExisted == 120) StubCheck.server((EntityPlayerMP) e.player);
    }

    /** FML posts it to a mod whose jar is not signed by its certificateFingerprint - this one names none */
    private static String fingerprintSeen;
    @Mod.EventHandler
    public void fingerprint(net.minecraftforge.fml.common.event.FMLFingerprintViolationEvent e) {
        fingerprintSeen = ("fingerprint violation dir=" + e.isDirectory() + " source=" + (e.getSource() == null ? null : e.getSource().getName())
            + " fingerprints=" + e.getFingerprints() + " expected=" + e.getExpectedFingerprint());
    }

    @SubscribeEvent
    public void leftClick(PlayerInteractEvent.LeftClickBlock e) {
        if (!e.getWorld().isRemote) log("leftclick " + e.getPos().getX() + " " + e.getPos().getY() + " " + e.getPos().getZ());
    }

    /* ---- the advancement: a jump grants it ---- */

    @SubscribeEvent
    public void jump(LivingEvent.LivingJumpEvent e) {
        if (e.getEntity() instanceof EntityPlayerMP) {
            log("jump listeners=" + JUMPED.listenerCount());
            JUMPED.trigger((EntityPlayerMP) e.getEntity());
        }
    }

    @SubscribeEvent
    public void advancement(AdvancementEvent e) {
        log("advancement " + e.getAdvancement().getId());
    }

    /* ---- the client: GameSettings once in a world, and LWJGL's events ---- */

    private static int clientTicks, keysLogged, mouseLogged;

    @SubscribeEvent
    public void clientTick(TickEvent.ClientTickEvent e) {
        if (e.phase != TickEvent.Phase.END) return;
        Minecraft mc = Minecraft.getMinecraft();
        if (mc.world == null || mc.player == null) return;
        if (++clientTicks == 40) {
            GameSettings s = mc.gameSettings;
            log("settings fov=" + s.fovSetting + " gamma=" + s.gammaSetting + " distance=" + s.renderDistanceChunks
                + " particles=" + s.particleSetting + " label=" + s.getKeyBinding(GameSettings.Options.RENDER_DISTANCE));
            s.gammaSetting = 0.75F;
            s.fovSetting = 90.0F;
            s.renderDistanceChunks = 5;
            s.setOptionValue(GameSettings.Options.PARTICLES, 1);
            s.saveOptions();
        }
        if (clientTicks == 100) StubCheck.client(mc);
        if (clientTicks >= 300 && clientTicks <= 800) StubCheck.screen(mc, clientTicks);
        if (clientTicks == 80) {
            GameSettings s = mc.gameSettings;
            log("settings after fov=" + s.fovSetting + " gamma=" + s.gammaSetting + " distance=" + s.renderDistanceChunks
                + " particles=" + s.particleSetting + " fovfloat=" + s.getOptionFloatValue(GameSettings.Options.FOV));
        }
    }

    @SubscribeEvent
    public void key(InputEvent.KeyInputEvent e) {
        if (keysLogged++ < 12)
            log("key event=" + org.lwjgl.input.Keyboard.getEventKey() + " state=" + org.lwjgl.input.Keyboard.getEventKeyState()
                + " char=" + (int) org.lwjgl.input.Keyboard.getEventCharacter() + " repeat=" + org.lwjgl.input.Keyboard.isRepeatEvent()
                + " queued=" + org.lwjgl.input.Keyboard.getNumKeyboardEvents());
    }

    @SubscribeEvent
    public void mouse(MouseEvent e) {
        if (mouseLogged++ < 12 && e.getButton() >= 0)
            log("mouse button=" + e.getButton() + " state=" + e.isButtonstate() + " lwjgl=" + org.lwjgl.input.Mouse.getEventButton()
                + " wheel=" + org.lwjgl.input.Mouse.getEventDWheel());
    }

    @SubscribeEvent
    public void mouseInput(InputEvent.MouseInputEvent e) {
        if (mouseLogged++ < 12)
            log("mouseinput button=" + org.lwjgl.input.Mouse.getEventButton() + " state=" + org.lwjgl.input.Mouse.getEventButtonState()
                + " wheel=" + org.lwjgl.input.Mouse.getEventDWheel());
    }
}
