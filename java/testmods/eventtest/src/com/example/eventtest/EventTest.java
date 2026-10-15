/* EventTest - a Forge mod that listens to Forge's game events, as the acceptance test for the layer's game events
 * (docs/manual ch. 19, src/mods.h MOD_EV_LIVING_UPDATE on).
 *
 * Written against the real Forge API. It writes config/eventtest.txt: one line the first time each event class is
 * seen (with what it carried), and a count of each when the server stops. It changes a few of them, so that a
 * scripted run can see the change take:
 *
 *   LivingFallEvent        a player's fall does no damage (multiplier 0)
 *   LivingDropsEvent       a zombie also drops an emerald
 *   LivingExperienceDropEvent  a zombie drops no experience
 *   HarvestDropsEvent      dirt drops a diamond instead of itself
 *   LivingKnockBackEvent   a skeleton is not knocked back */
package com.example.eventtest;

import java.io.File;
import java.io.FileWriter;
import java.util.Map;
import java.util.TreeMap;

import net.minecraft.entity.Entity;
import net.minecraft.entity.item.EntityItem;
import net.minecraft.entity.monster.EntitySkeleton;
import net.minecraft.entity.monster.EntityZombie;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.init.Blocks;
import net.minecraft.init.Items;
import net.minecraft.item.ItemStack;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.entity.EntityMountEvent;
import net.minecraftforge.event.entity.EntityStruckByLightningEvent;
import net.minecraftforge.event.entity.EntityTravelToDimensionEvent;
import net.minecraftforge.event.entity.item.ItemExpireEvent;
import net.minecraftforge.event.entity.item.ItemTossEvent;
import net.minecraftforge.event.entity.living.EnderTeleportEvent;
import net.minecraftforge.event.entity.living.LivingDamageEvent;
import net.minecraftforge.event.entity.living.LivingDropsEvent;
import net.minecraftforge.event.entity.living.LivingEquipmentChangeEvent;
import net.minecraftforge.event.entity.living.LivingEvent;
import net.minecraftforge.event.entity.living.LivingExperienceDropEvent;
import net.minecraftforge.event.entity.living.LivingFallEvent;
import net.minecraftforge.event.entity.living.LivingHealEvent;
import net.minecraftforge.event.entity.living.LivingKnockBackEvent;
import net.minecraftforge.event.entity.living.LivingSetAttackTargetEvent;
import net.minecraftforge.event.entity.living.LivingSpawnEvent;
import net.minecraftforge.event.entity.player.PlayerDropsEvent;
import net.minecraftforge.event.entity.player.PlayerEvent;
import net.minecraftforge.event.entity.player.PlayerInteractEvent;
import net.minecraftforge.event.entity.player.PlayerPickupXpEvent;
import net.minecraftforge.event.entity.player.PlayerSleepInBedEvent;
import net.minecraftforge.event.entity.player.PlayerWakeUpEvent;
import net.minecraftforge.event.world.BlockEvent;
import net.minecraftforge.event.world.ChunkEvent;
import net.minecraftforge.event.world.NoteBlockEvent;
import net.minecraftforge.fml.common.Mod;
import net.minecraftforge.fml.common.event.FMLPreInitializationEvent;
import net.minecraftforge.fml.common.event.FMLServerStoppingEvent;
import net.minecraftforge.fml.common.eventhandler.SubscribeEvent;

@Mod(modid = EventTest.MODID, name = "EventTest", version = "1.0.0")
public class EventTest {
    public static final String MODID = "eventtest";

    private static File out;
    private static final Map<String, Integer> COUNTS = new TreeMap<>();

    @Mod.EventHandler
    public void preInit(FMLPreInitializationEvent e) {
        out = new File(e.getModConfigurationDirectory(), "eventtest.txt");
        out.delete();
        MinecraftForge.EVENT_BUS.register(this);
    }

    @Mod.EventHandler
    public void stopping(FMLServerStoppingEvent e) {
        StringBuilder b = new StringBuilder("counts");
        for (Map.Entry<String, Integer> c : COUNTS.entrySet()) b.append(' ').append(c.getKey()).append('=').append(c.getValue());
        write(b.toString());
    }

    private static synchronized void seen(String name, String what) {
        Integer n = COUNTS.get(name);
        COUNTS.put(name, n == null ? 1 : n + 1);
        if (n == null) write(name + " " + what);
    }

    private static synchronized void write(String line) {
        try (FileWriter w = new FileWriter(out, true)) { w.write(line + "\n"); } catch (Exception ignored) { /* no file */ }
    }

    private static String who(Entity e) { return e == null ? "null" : e.getClass().getSimpleName() + "#" + e.getEntityId(); }

    @SubscribeEvent public void update(LivingEvent.LivingUpdateEvent e) { seen("LivingUpdate", who(e.getEntity()) + " remote=" + e.getEntity().world.isRemote); }
    @SubscribeEvent public void jump(LivingEvent.LivingJumpEvent e) { seen("LivingJump", who(e.getEntity())); }

    @SubscribeEvent public void fall(LivingFallEvent e) {
        seen("LivingFall", who(e.getEntity()) + " distance=" + e.getDistance());
        if (e.getEntity() instanceof EntityPlayer) e.setDamageMultiplier(0.0F);
    }

    @SubscribeEvent public void drops(LivingDropsEvent e) {
        StringBuilder b = new StringBuilder(who(e.getEntity()) + " looting=" + e.getLootingLevel() + " source=" + e.getSource().getDamageType());
        for (EntityItem it : e.getDrops()) b.append(' ').append(it.getItem().getItem().getRegistryName()).append('x').append(it.getItem().getCount());
        seen(e instanceof PlayerDropsEvent ? "PlayerDrops" : "LivingDrops", b.toString());
        if (e.getEntity() instanceof EntityZombie)
            e.getDrops().add(new EntityItem(e.getEntity().world, e.getEntity().posX, e.getEntity().posY, e.getEntity().posZ, new ItemStack(Items.EMERALD)));
    }

    @SubscribeEvent public void xp(LivingExperienceDropEvent e) {
        seen("LivingExperienceDrop", who(e.getEntity()) + " xp=" + e.getDroppedExperience());
        if (e.getEntity() instanceof EntityZombie) e.setDroppedExperience(0);
    }

    @SubscribeEvent public void target(LivingSetAttackTargetEvent e) { seen("LivingSetAttackTarget", who(e.getEntity()) + " -> " + who(e.getTarget())); }
    @SubscribeEvent public void potionApplicable(net.minecraftforge.event.entity.living.PotionEvent.PotionApplicableEvent e) {
        seen("PotionApplicable", who(e.getEntity()) + " " + e.getPotionEffect().getPotion().getRegistryName());
        // poison is refused, so /effect poison does nothing and the log shows no PotionAdded for it
        if (e.getPotionEffect().getPotion() == net.minecraft.init.MobEffects.POISON) e.setResult(net.minecraftforge.fml.common.eventhandler.Event.Result.DENY);
    }
    @SubscribeEvent public void potionAdded(net.minecraftforge.event.entity.living.PotionEvent.PotionAddedEvent e) {
        seen("PotionAdded", who(e.getEntity()) + " " + e.getPotionEffect().getPotion().getRegistryName() + " old=" + (e.getOldPotionEffect() != null));
    }
    @SubscribeEvent public void potionRemove(net.minecraftforge.event.entity.living.PotionEvent.PotionRemoveEvent e) {
        seen("PotionRemove", who(e.getEntity()) + " " + e.getPotion().getRegistryName());
    }
    @SubscribeEvent public void potionExpiry(net.minecraftforge.event.entity.living.PotionEvent.PotionExpiryEvent e) {
        seen("PotionExpiry", who(e.getEntity()) + " " + e.getPotionEffect().getPotion().getRegistryName());
    }
    @SubscribeEvent public void flyableFall(net.minecraftforge.event.entity.player.PlayerFlyableFallEvent e) {
        seen("PlayerFlyableFall", who(e.getEntity()) + " distance=" + e.getDistance());
    }
    @SubscribeEvent public void specialSpawn(net.minecraftforge.event.entity.living.LivingSpawnEvent.SpecialSpawn e) {
        seen("SpecialSpawn", who(e.getEntity()));
    }
    @SubscribeEvent public void heal(LivingHealEvent e) { seen("LivingHeal", who(e.getEntity()) + " amount=" + e.getAmount()); }
    @SubscribeEvent public void damage(LivingDamageEvent e) { seen("LivingDamage", who(e.getEntity()) + " " + e.getSource().getDamageType() + " amount=" + e.getAmount()); }

    @SubscribeEvent public void knock(LivingKnockBackEvent e) {
        seen("LivingKnockBack", who(e.getEntity()) + " strength=" + e.getStrength());
        if (e.getEntity() instanceof EntitySkeleton) e.setCanceled(true);
    }

    @SubscribeEvent public void lightning(EntityStruckByLightningEvent e) { seen("EntityStruckByLightning", who(e.getEntity())); }
    @SubscribeEvent public void mount(EntityMountEvent e) { seen("EntityMount", who(e.getEntityMounting()) + " on " + who(e.getEntityBeingMounted()) + " mounting=" + e.isMounting()); }
    @SubscribeEvent public void travel(EntityTravelToDimensionEvent e) { seen("EntityTravelToDimension", who(e.getEntity()) + " to=" + e.getDimension()); }
    @SubscribeEvent public void toss(ItemTossEvent e) { seen("ItemToss", e.getEntityItem().getItem().getItem().getRegistryName() + " by " + who(e.getPlayer())); }
    @SubscribeEvent public void expire(ItemExpireEvent e) { seen("ItemExpire", who(e.getEntity()) + " extra=" + e.getExtraLife()); }
    @SubscribeEvent public void interact(PlayerInteractEvent.EntityInteract e) { seen("EntityInteract", who(e.getEntityPlayer()) + " -> " + who(e.getTarget())); }
    @SubscribeEvent public void click(PlayerInteractEvent.LeftClickBlock e) { seen("LeftClickBlock", who(e.getEntityPlayer()) + " at " + e.getPos()); }
    @SubscribeEvent public void clone(PlayerEvent.Clone e) { seen("Clone", who(e.getEntityPlayer()) + " from " + who(e.getOriginal()) + " death=" + e.isWasDeath() + " same=" + (e.getEntityPlayer() == e.getOriginal())); }
    @SubscribeEvent public void track(PlayerEvent.StartTracking e) { seen("StartTracking", who(e.getEntityPlayer()) + " sees " + who(e.getTarget())); }
    @SubscribeEvent public void untrack(PlayerEvent.StopTracking e) { seen("StopTracking", who(e.getEntityPlayer()) + " lost " + who(e.getTarget())); }
    @SubscribeEvent public void sleep(PlayerSleepInBedEvent e) { seen("PlayerSleepInBed", who(e.getEntityPlayer()) + " at " + e.getPos()); }
    @SubscribeEvent public void wake(PlayerWakeUpEvent e) { seen("PlayerWakeUp", who(e.getEntityPlayer())); }
    @SubscribeEvent public void orb(PlayerPickupXpEvent e) { seen("PlayerPickupXp", who(e.getEntityPlayer()) + " value=" + e.getOrb().getXpValue()); }

    @SubscribeEvent public void harvest(BlockEvent.HarvestDropsEvent e) {
        StringBuilder b = new StringBuilder(e.getState().getBlock().getRegistryName() + " at " + e.getPos() + " by " + who(e.getHarvester()) + " chance=" + e.getDropChance());
        for (ItemStack s : e.getDrops()) b.append(' ').append(s.getItem().getRegistryName()).append('x').append(s.getCount());
        seen("HarvestDrops", b.toString());
        if (e.getState().getBlock() == Blocks.DIRT) {
            e.getDrops().clear();
            e.getDrops().add(new ItemStack(Items.DIAMOND));
            e.setDropChance(1.0F);
        }
    }

    @SubscribeEvent public void chunk(ChunkEvent.Load e) { seen("ChunkLoad", e.getChunk().x + "," + e.getChunk().z + " remote=" + e.getWorld().isRemote); }
    @SubscribeEvent public void chunkGone(ChunkEvent.Unload e) { seen("ChunkUnload", e.getChunk().x + "," + e.getChunk().z); }
    @SubscribeEvent public void cropPre(BlockEvent.CropGrowEvent.Pre e) { seen("CropGrowPre", String.valueOf(e.getPos())); }
    @SubscribeEvent public void cropPost(BlockEvent.CropGrowEvent.Post e) { seen("CropGrowPost", String.valueOf(e.getPos())); }
    @SubscribeEvent public void spawn(LivingSpawnEvent.CheckSpawn e) { seen("CheckSpawn", who(e.getEntity()) + " spawner=" + e.isSpawner()); }
    @SubscribeEvent public void despawn(LivingSpawnEvent.AllowDespawn e) { seen("AllowDespawn", who(e.getEntity())); }
    @SubscribeEvent public void ender(EnderTeleportEvent e) { seen("EnderTeleport", who(e.getEntity()) + " to " + e.getTargetX() + "," + e.getTargetY() + "," + e.getTargetZ()); }
    @SubscribeEvent public void equip(LivingEquipmentChangeEvent e) { seen("LivingEquipmentChange", who(e.getEntity()) + " " + e.getSlot() + " " + e.getFrom().getItem().getRegistryName() + " -> " + e.getTo().getItem().getRegistryName()); }
    @SubscribeEvent public void note(NoteBlockEvent.Play e) { seen("NotePlay", e.getInstrument() + " " + e.getVanillaNoteId()); }
    @SubscribeEvent public void trample(BlockEvent.FarmlandTrampleEvent e) { seen("FarmlandTrample", who(e.getEntity())); }
    @SubscribeEvent public void connected(net.minecraftforge.fml.common.network.FMLNetworkEvent.ClientConnectedToServerEvent e) { seen("ClientConnected", "local=" + e.isLocal()); }
    @SubscribeEvent public void fov(net.minecraftforge.client.event.FOVUpdateEvent e) { seen("FOVUpdate", "fov=" + e.getFov()); }
    @SubscribeEvent public void neighbor(BlockEvent.NeighborNotifyEvent e) { seen("NeighborNotify", e.getState().getBlock().getRegistryName() + " at " + e.getPos()); }
    @SubscribeEvent public void open(net.minecraftforge.event.entity.player.PlayerContainerEvent.Open e) { seen("ContainerOpen", String.valueOf(e.getContainer())); }
    @SubscribeEvent public void close(net.minecraftforge.event.entity.player.PlayerContainerEvent.Close e) { seen("ContainerClose", String.valueOf(e.getContainer())); }
    @SubscribeEvent public void looting(net.minecraftforge.event.entity.living.LootingLevelEvent e) { seen("LootingLevel", who(e.getEntity()) + " level=" + e.getLootingLevel()); }
    @SubscribeEvent public void loot(net.minecraftforge.event.LootTableLoadEvent e) {
        seen("LootTableLoad", String.valueOf(e.getName()));
        if (e.getName().toString().equals("minecraft:entities/zombie")) {
            net.minecraft.world.storage.loot.LootEntry entry = new net.minecraft.world.storage.loot.LootEntryItem(Items.GOLD_NUGGET, 1, 0,
                new net.minecraft.world.storage.loot.functions.LootFunction[0], new net.minecraft.world.storage.loot.conditions.LootCondition[0], "eventtest:nugget");
            e.getTable().addPool(new net.minecraft.world.storage.loot.LootPool(new net.minecraft.world.storage.loot.LootEntry[] {entry},
                new net.minecraft.world.storage.loot.conditions.LootCondition[0], new net.minecraft.world.storage.loot.RandomValueRange(1),
                new net.minecraft.world.storage.loot.RandomValueRange(0), "eventtest"));
        }
    }
    @SubscribeEvent public void sound(net.minecraftforge.client.event.sound.PlaySoundEvent e) { seen("PlaySound", e.getName()); }
    @SubscribeEvent public void tooltip(net.minecraftforge.event.entity.player.ItemTooltipEvent e) { seen("ItemTooltip", e.getItemStack().getItem().getRegistryName() + " lines=" + e.getToolTip().size()); e.getToolTip().add("eventtest was here"); }
    @SubscribeEvent public void impact(net.minecraftforge.event.entity.ProjectileImpactEvent e) { seen("ProjectileImpact", who(e.getEntity())); }
    @SubscribeEvent public void detonate(net.minecraftforge.event.world.ExplosionEvent.Detonate e) { seen("ExplosionDetonate", e.getAffectedBlocks().size() + " blocks, " + e.getAffectedEntities().size() + " entities"); }
    @SubscribeEvent public void mouse(net.minecraftforge.client.event.MouseEvent e) { seen("MouseEvent", "button=" + e.getButton() + " dwheel=" + e.getDwheel()); }
    @SubscribeEvent public void useStart(net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Start e) { seen("UseItemStart", e.getItem().getItem().getRegistryName() + " " + e.getDuration()); }
    @SubscribeEvent public void useFinish(net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Finish e) { seen("UseItemFinish", e.getItem().getItem().getRegistryName() + " -> " + e.getResultStack()); }
    @SubscribeEvent public void crit(net.minecraftforge.event.entity.player.CriticalHitEvent e) { seen("CriticalHit", who(e.getTarget()) + " vanilla=" + e.isVanillaCritical()); }
}
