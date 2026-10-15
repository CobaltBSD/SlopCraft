/* StubTest - a Forge mod that calls the members of the engine's classes that used to answer a constant or do
 * nothing (the forge stubs sweep, docs/manual ch. 19), and writes config/stubtest.txt: a PASS or FAIL line for each,
 * with what it answered, and the client's own view of what the server changed.
 *
 * Written against the real Forge API. Run it in a new world in creative mode with options.txt saying mainHand:left;
 * from the 40th tick of the server's player on it:
 *
 *   attributes   the player has vanilla's (ATTACK_DAMAGE 1.0, MOVEMENT_SPEED 0.1, LUCK), getLuck follows a modifier
 *                put on generic.luck, and the client's player sees it (SPacketEntityProperties) - so the engine has it
 *   statistics   addStat counts in the engine's table (getStatFile().readStat) and in a stat objective's score;
 *                takeStat zeroes both; 3 more are left for the save (<world>/stats/<uuid>.json)
 *   recipes      unlockRecipes / resetRecipes change the engine's recipe book (/recipe take says whether it has it)
 *   level        WorldInfo's name, map features, commands, border; the server's folder; canSendCommands
 *   teams        canAttackPlayer and isOnSameTeam by a team without friendly fire; a zombie's getTeam
 *   explosion    a mod's own Explosion: doExplosionA lists blocks; cleared, doExplosionB breaks nothing; not cleared
 *                it breaks them
 *   item age     setNoDespawn before the item is in the world
 *   light        setLightFor
 *   chunk        isLoaded of the player's chunk and of one far away
 *   main hand    getPrimaryHand on both sides is the option (left)
 *   sleep        trySleep in a bed the mod places, at night: sleeping on both sides, the timer counts, wakeUpPlayer
 *                with setSpawn makes the bed the spawn point */
package com.example.stubtest;

import java.io.File;
import java.io.FileWriter;
import java.util.UUID;

import net.minecraft.block.BlockBed;
import net.minecraft.block.BlockHorizontal;
import net.minecraft.block.state.IBlockState;
import net.minecraft.client.Minecraft;
import net.minecraft.entity.SharedMonsterAttributes;
import net.minecraft.entity.ai.attributes.AttributeModifier;
import net.minecraft.entity.ai.attributes.IAttributeInstance;
import net.minecraft.entity.item.EntityItem;
import net.minecraft.entity.monster.EntityZombie;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.init.Blocks;
import net.minecraft.init.Items;
import net.minecraft.item.ItemStack;
import net.minecraft.item.crafting.CraftingManager;
import net.minecraft.item.crafting.IRecipe;
import net.minecraft.scoreboard.ScoreObjective;
import net.minecraft.scoreboard.Scoreboard;
import net.minecraft.server.MinecraftServer;
import net.minecraft.stats.StatBase;
import net.minecraft.stats.StatList;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.EnumSkyBlock;
import net.minecraft.world.Explosion;
import net.minecraft.world.World;
import net.minecraft.world.storage.WorldInfo;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;
import net.minecraftforge.fml.common.gameevent.TickEvent;

@Mod(modid = StubTest.MODID, name = "StubTest", version = "1.0.0")
public class StubTest {
    public static final String MODID = "stubtest";
    private static final UUID LUCK_ID = UUID.fromString("5d6f0ba2-1186-46ac-b896-c61c5cee99cc");

    private static File out;
    private int ticks;
    private BlockPos stone1, stone2, head, light;
    private EntityItem item;
    private Explosion cleared;
    private String clientLast = "";

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        out = new File(e.getModConfigurationDirectory(), "stubtest.txt");
        out.delete();
        MinecraftForge.EVENT_BUS.register(this);
    }

    private static synchronized void write(String line) {
        try (FileWriter w = new FileWriter(out, true)) { w.write(line + "\n"); } catch (Exception ignored) { /* no file */ }
    }

    private static void check(String name, boolean ok, Object what) { write((ok ? "PASS " : "FAIL ") + name + " " + what); }

    private static int run(MinecraftServer s, String command) {
        try { return s.getCommandManager().executeCommand(s, command); }
        catch (RuntimeException e) { write("ERROR command " + command + " " + e); return -1; }
    }

    @SubscribeEvent
    public void tick(TickEvent.PlayerTickEvent e) {
        if (e.phase != TickEvent.Phase.END || e.player.world.isRemote || !(e.player instanceof EntityPlayerMP)) return;
        EntityPlayerMP p = (EntityPlayerMP) e.player;
        try { step(p, ++ticks); }
        catch (Throwable t) { write("ERROR tick " + ticks + " " + t); for (StackTraceElement s : t.getStackTrace()) write("    at " + s); }
    }

    private void step(EntityPlayerMP p, int t) {
        World w = p.world;
        MinecraftServer s = p.getServer();
        BlockPos at = new BlockPos(p.posX, p.posY, p.posZ);
        if (t == 40) {
            write("player " + p.getName() + " at " + at);
            /* ---- attributes */
            IAttributeInstance dmg = p.getEntityAttribute(SharedMonsterAttributes.ATTACK_DAMAGE);
            check("attr.attack_damage", dmg != null && dmg.getBaseValue() == 1.0D, dmg == null ? "null" : dmg.getBaseValue());
            IAttributeInstance speed = p.getEntityAttribute(SharedMonsterAttributes.MOVEMENT_SPEED);
            check("attr.movement_speed", speed != null && Math.abs(speed.getBaseValue() - 0.1D) < 1e-6, speed == null ? "null" : speed.getBaseValue());
            check("luck.zero", p.getLuck() == 0.0F, p.getLuck());
            IAttributeInstance luck = p.getEntityAttribute(SharedMonsterAttributes.LUCK);
            luck.applyModifier(new AttributeModifier(LUCK_ID, "stubtest luck", 2.0D, 0));
            check("luck.modifier", p.getLuck() == 2.0F && luck.getModifier(LUCK_ID) != null, p.getLuck());
            boolean threw = false;
            try { luck.applyModifier(new AttributeModifier(LUCK_ID, "again", 1.0D, 0)); } catch (IllegalArgumentException x) { threw = true; }
            check("luck.modifier_twice_throws", threw, threw);
            /* ---- statistics */
            StatBase apple = StatList.getObjectUseStats(Items.APPLE);
            run(s, "scoreboard objectives add st " + apple.statId);
            p.addStat(apple, 5);
            Scoreboard sb = w.getScoreboard();
            ScoreObjective obj = sb.getObjective("st");
            int score = obj == null ? -1 : sb.getOrCreateScore(p.getName(), obj).getScorePoints();
            check("stat.add", p.getStatFile().readStat(apple) == 5 && score == 5, "file=" + p.getStatFile().readStat(apple) + " score=" + score);
            p.takeStat(apple);
            score = obj == null ? -1 : sb.getOrCreateScore(p.getName(), obj).getScorePoints();
            check("stat.take", p.getStatFile().readStat(apple) == 0 && score == 0, "file=" + p.getStatFile().readStat(apple) + " score=" + score);
            p.addStat(apple, 3);
            /* ---- recipes */
            int before = run(s, "recipe take " + p.getName() + " minecraft:stick");
            p.unlockRecipes(new ResourceLocation[] {new ResourceLocation("minecraft:stick")});
            int had = run(s, "recipe take " + p.getName() + " minecraft:stick");
            p.unlockRecipes(new ResourceLocation[] {new ResourceLocation("minecraft:stick")});
            java.util.List<IRecipe> l = new java.util.ArrayList<>();
            l.add(CraftingManager.getRecipe(new ResourceLocation("minecraft:stick")));
            p.resetRecipes(l);
            int after = run(s, "recipe take " + p.getName() + " minecraft:stick");
            check("recipes", before == 0 && had == 1 && after == 0, "before=" + before + " unlocked=" + had + " reset=" + after);
            /* ---- the level and the server */
            WorldInfo info = w.getWorldInfo();
            write("INFO worldinfo name=" + info.getWorldName());
            check("worldinfo.features", info.isMapFeaturesEnabled() && info.isInitialized(), info.isMapFeaturesEnabled() + " " + info.isInitialized());
            write("INFO worldinfo commands=" + info.areCommandsAllowed() + " locked=" + info.isDifficultyLocked() + " options='"
                  + info.getGeneratorOptions() + "' folder=" + s.getFolderName());
            check("server.can_send_commands", s.getPlayerList().canSendCommands(p.getGameProfile()) == info.areCommandsAllowed(),
                  s.getPlayerList().canSendCommands(p.getGameProfile()));
            run(s, "worldborder set 1000");
            run(s, "worldborder center 10 20");
            /* ---- teams */
            check("team.none_attack", p.canAttackPlayer(p), true);
            run(s, "scoreboard teams add stt");
            run(s, "scoreboard teams option stt friendlyfire false");
            run(s, "scoreboard teams join stt " + p.getName());
            /* ---- a mod's own explosion */
            stone1 = at.add(6, 0, 0);
            stone2 = at.add(-6, 0, 0);
            for (BlockPos b : new BlockPos[] {stone1, stone2}) w.setBlockState(b, Blocks.STONE.getDefaultState(), 3);
            cleared = new Explosion(w, null, stone1.getX() + 0.5D, stone1.getY() + 1.5D, stone1.getZ() + 0.5D, 3.0F, false, true);
            cleared.doExplosionA();
            boolean listed = cleared.getAffectedBlockPositions().contains(stone1);
            cleared.clearAffectedBlockPositions();
            cleared.doExplosionB(true);
            Explosion full = new Explosion(w, null, stone2.getX() + 0.5D, stone2.getY() + 1.5D, stone2.getZ() + 0.5D, 3.0F, false, true);
            full.doExplosionA();
            boolean listed2 = full.getAffectedBlockPositions().contains(stone2);
            full.doExplosionB(true);
            check("explosion.a_lists", listed && listed2, listed + " " + listed2 + " n=" + full.getAffectedBlockPositions().size());
            /* ---- an item's age */
            item = new EntityItem(w, p.posX, p.posY + 3.0D, p.posZ + 3.0D, new ItemStack(Items.APPLE));
            item.setNoDespawn();
            w.spawnEntity(item);
            /* ---- light */
            light = at.add(0, 12, 0);
            w.setLightFor(EnumSkyBlock.BLOCK, light, 13);
            check("light.set", w.getLightFor(EnumSkyBlock.BLOCK, light) == 13, w.getLightFor(EnumSkyBlock.BLOCK, light));
            /* ---- chunks */
            check("chunk.loaded", w.getChunk(at).isLoaded() && !w.getChunk(100000, 100000).isLoaded(),
                  w.getChunk(at).isLoaded() + " " + w.getChunk(100000, 100000).isLoaded());
            /* ---- main hand, elytra */
            check("hand.server", p.getPrimaryHand() == net.minecraft.util.EnumHandSide.LEFT, p.getPrimaryHand());
            check("elytra.ticks", p.getTicksElytraFlying() == 0, p.getTicksElytraFlying());
            /* ---- the attack cooldown, the score, the skin parts */
            float charged = p.getCooledAttackStrength(0.0F);
            p.resetCooldown();
            float reset = p.getCooledAttackStrength(0.0F);
            check("cooldown", charged == 1.0F && reset == 0.0F, charged + " " + reset);
            p.setScore(7);
            p.addScore(3);
            check("score", p.getScore() == 10, p.getScore());
            check("skin_parts", p.isWearing(net.minecraft.entity.player.EnumPlayerModelParts.HAT), p.isWearing(net.minecraft.entity.player.EnumPlayerModelParts.HAT));
            /* ---- the inventory's vanilla bodies over the engine's slots */
            int empty0 = p.inventory.getFirstEmptyStack();
            p.inventory.addItemStackToInventory(new ItemStack(Items.APPLE, 3));
            int stored = p.inventory.storeItemStack(new ItemStack(Items.APPLE));
            int empty1 = p.inventory.getFirstEmptyStack();
            int tagged = p.inventory.writeToNBT(new net.minecraft.nbt.NBTTagList()).tagCount();
            check("inventory.vanilla", empty0 == 0 && stored == 0 && empty1 == 1 && tagged == 1,
                  "empty " + empty0 + " stored " + stored + " then " + empty1 + " tags " + tagged);
        } else if (t == 45) {
            WorldInfo info = w.getWorldInfo();
            // CommandWorldBorder's centre of block coordinates is the block's middle: 10.5, 20.5
            check("worldinfo.border", info.getBorderSize() == 1000.0D && info.getBorderCenterX() == 10.5D && info.getBorderCenterZ() == 20.5D,
                  info.getBorderSize() + " " + info.getBorderCenterX() + " " + info.getBorderCenterZ());
            check("team.no_friendly_fire", !p.canAttackPlayer(p) && p.isOnSameTeam(p), p.canAttackPlayer(p) + " " + p.isOnSameTeam(p));
            EntityZombie z = new EntityZombie(w);
            z.setLocationAndAngles(p.posX + 3.0D, p.posY, p.posZ - 3.0D, 0.0F, 0.0F);
            z.enablePersistence();
            boolean spawned = w.spawnEntity(z);
            run(s, "scoreboard teams join stt " + z.getCachedUniqueIdString());
            check("team.zombie", spawned && z.getTeam() != null && z.isOnSameTeam(p), spawned + " " + z.getTeam());
            net.minecraft.nbt.NBTTagCompound tag = z.writeToNBT(new net.minecraft.nbt.NBTTagCompound());
            check("nbt.write", tag.hasKey("CanBreakDoors") && tag.hasKey("Health") && tag.hasKey("Pos") && !tag.hasKey("id"), tag.getKeySet());
            tag.setString("CustomName", "Bob");
            z.readFromNBT(tag);
            check("nbt.read", "Bob".equals(z.getCustomNameTag()), z.getCustomNameTag());
            z.setDead();
            check("explosion.cleared_breaks_nothing", w.getBlockState(stone1).getBlock() == Blocks.STONE, w.getBlockState(stone1));
            check("explosion.breaks", w.getBlockState(stone2).getBlock() != Blocks.STONE, w.getBlockState(stone2));
            check("item.no_despawn", item.getAge() < -5900, item.getAge());
            run(s, "time set 13000");
        } else if (t == 60) {
            BlockPos foot = at.add(1, 0, 0);
            head = foot.east();
            IBlockState bed = Blocks.BED.getDefaultState().withProperty(BlockHorizontal.FACING, EnumFacing.EAST);
            w.setBlockState(foot.down(), Blocks.STONE.getDefaultState(), 3);
            w.setBlockState(head.down(), Blocks.STONE.getDefaultState(), 3);
            w.setBlockState(foot, bed.withProperty(BlockBed.PART, BlockBed.EnumPartType.FOOT), 3);
            w.setBlockState(head, bed.withProperty(BlockBed.PART, BlockBed.EnumPartType.HEAD), 3);
            EntityPlayer.SleepResult r = p.trySleep(head);
            check("sleep.try", r == EntityPlayer.SleepResult.OK && p.isPlayerSleeping(), r + " sleeping=" + p.isPlayerSleeping());
        } else if (t == 70) {
            check("sleep.timer", p.isPlayerSleeping() && p.getSleepTimer() > 0, p.getSleepTimer());
            p.wakeUpPlayer(true, true, true);
            check("sleep.wake", !p.isPlayerSleeping(), p.isPlayerSleeping());
            BlockPos spawn = p.getBedLocation(0);
            check("sleep.spawn", head.equals(spawn), spawn);
        } else if (t == 80) {
            p.getEntityAttribute(SharedMonsterAttributes.LUCK).removeModifier(LUCK_ID);
            check("luck.removed", p.getLuck() == 0.0F, p.getLuck());
            run(s, "effect " + p.getName() + " minecraft:luck 60 2");
        } else if (t == 82) {
            check("luck.effect", p.getLuck() == 3.0F, p.getLuck());
        } else if (t == 100) {
            write("DONE");
        }
    }

    /* ---- the client's sounds: a mod's own MovingSound through the SoundHandler's SoundManager */
    private static final class Loop extends net.minecraft.client.audio.MovingSound {
        int updates;
        final EntityPlayer p;
        Loop(EntityPlayer p) {
            super(net.minecraft.init.SoundEvents.BLOCK_PORTAL_AMBIENT, net.minecraft.util.SoundCategory.BLOCKS);
            this.p = p;
            this.repeat = true;
            this.volume = 0.5F;
        }
        @Override public void update() {
            updates++;
            xPosF = (float) p.posX; yPosF = (float) p.posY; zPosF = (float) p.posZ;
            if (updates >= 30) donePlaying = true;
        }
    }
    private int clientTicks;
    private Loop loop;
    private int heard, posted;

    @SubscribeEvent
    public void sound(net.minecraftforge.client.event.sound.PlaySoundEvent e) { if (loop != null && e.getSound() == loop) posted++; }

    /** the client's own view: its player's main hand, luck and sleep, written when they change */
    @SubscribeEvent
    public void client(TickEvent.ClientTickEvent e) {
        if (e.phase != TickEvent.Phase.END) return;
        Minecraft mc = Minecraft.getMinecraft();
        EntityPlayer p = mc.player;
        if (p == null) return;
        String now = "hand=" + p.getPrimaryHand() + " luck=" + p.getLuck() + " sleeping=" + p.isPlayerSleeping();
        if (!now.equals(clientLast)) { clientLast = now; write("CLIENT " + now); }
        int t = ++clientTicks;
        if (t == 30) {
            check("client.sound_level", mc.gameSettings.getSoundLevel(net.minecraft.util.SoundCategory.MASTER) > 0.0F,
                  mc.gameSettings.getSoundLevel(net.minecraft.util.SoundCategory.MASTER));
            check("client.server_data", mc.getCurrentServerData() == null, mc.getCurrentServerData());
            write("INFO client inGameHasFocus=" + mc.inGameHasFocus);
            mc.getSoundHandler().addListener((sound, accessor) -> { if (sound == loop) heard++; });
            loop = new Loop(p);
            mc.getSoundHandler().playSound(loop);
            check("sound.play", posted == 1 && heard == 1 && loop.getSound() != null && !"missing_sound".equals(loop.getSound().getSoundLocation().getPath()),
                  "posted=" + posted + " heard=" + heard + " sound=" + (loop.getSound() == null ? null : loop.getSound().getSoundLocation()));
        } else if (t == 40) {
            check("sound.ticked", loop.updates >= 9 && loop.updates <= 11, loop.updates + " playing=" + mc.getSoundHandler().isSoundPlaying(loop));
        } else if (t == 90) {
            check("sound.done", loop.updates == 30 && !mc.getSoundHandler().isSoundPlaying(loop), loop.updates + " playing=" + mc.getSoundHandler().isSoundPlaying(loop));
        }
    }
}
