/* GameEvents - the rest of Forge's game events, from the engine's bus (src/mods.h, MOD_EV_LIVING_UPDATE on): each is
 * posted as the Forge event it stands for, where Forge's patches to vanilla post it, and what a handler changes of it
 * - an amount, a target, the drops, a result - goes back to the engine through the out fields below, which
 * forge_ext.c reads after Events.fireEx.
 *
 * These come once per entity, block or chunk, so the engine sends one only while a handler listens for its class:
 * gate() answers which, and forge_ext.c asks it whenever Forge's bus has changed (EventBus.sc_generation). An
 * entity a mod's class simulates (Sim) posts its own LivingUpdateEvent, LivingJumpEvent, LivingDropsEvent and
 * LivingSetAttackTargetEvent from vanilla's bytecode, so those are not posted again for it here. A player's
 * LivingUpdateEvent is Events.worldTick's, where FML's PlayerTickEvent brackets it. */
package slopcraft.forge;

import java.util.ArrayList;
import java.util.List;

import net.minecraft.block.state.IBlockState;
import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLiving;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.item.EntityItem;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.inventory.EntityEquipmentSlot;
import net.minecraft.item.ItemStack;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.nbt.NBTTagList;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.EnumHand;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.World;
import net.minecraftforge.common.MinecraftForge;
import net.minecraftforge.event.entity.living.LivingEvent;
import net.minecraftforge.fml.common.eventhandler.Event;
import net.minecraftforge.fml.common.eventhandler.EventBus;

public final class GameEvents {
    private GameEvents() {}

    /* src/mods.h MOD_EV_*: the first gated one and the rest in order */
    static final int LIVING_UPDATE = 29, LIVING_JUMP = 30, LIVING_FALL = 31, LIVING_DROPS = 32, LIVING_XP_DROP = 33,
        LIVING_SET_TARGET = 34, LIVING_HEAL = 35, LIVING_DAMAGE = 36, LIVING_KNOCKBACK = 37, STRUCK_BY_LIGHTNING = 38,
        ENTITY_MOUNT = 39, TRAVEL_DIMENSION = 40, ITEM_TOSS = 41, ITEM_EXPIRE = 42, ENTITY_INTERACT = 43,
        BLOCK_CLICK = 44, PLAYER_CLONE = 45, START_TRACKING = 46, STOP_TRACKING = 47, PLAYER_SLEEP = 48,
        PLAYER_WAKE = 49, PICKUP_XP = 50, HARVEST_DROPS = 51, CHUNK_LOAD = 52, CHUNK_UNLOAD = 53, CROP_GROW_PRE = 54,
        CROP_GROW_POST = 55, CHECK_SPAWN = 56, ALLOW_DESPAWN = 57, ENDER_TELEPORT = 58, EQUIPMENT_CHANGE = 59,
        NOTE_PLAY = 60, FARMLAND_TRAMPLE = 61, CLIENT_CONNECT = 62, CLIENT_DISCONNECT = 63, FOV_UPDATE = 64,
        ENTITY_INTERACT_AT = 65, PLAYER_SET_SPAWN = 66, EXPLOSION_DETONATE = 67, NEIGHBOR_NOTIFY = 68,
        CONTAINER_OPEN = 69, CONTAINER_CLOSE = 70, CLICK_EMPTY = 71, USE_HOE = 72, ARROW_NOCK = 73, ARROW_LOOSE = 74,
        USE_ITEM_START = 75, USE_ITEM_TICK = 76, USE_ITEM_STOP = 77, USE_ITEM_FINISH = 78, CRITICAL_HIT = 79,
        SLEEP_TIME_CHECK = 80, SLEEP_LOCATION_CHECK = 81, LOOTING_LEVEL = 82, ANVIL_UPDATE = 83, ANVIL_REPAIR = 84,
        PROJECTILE_IMPACT = 85, ANIMAL_TAME = 86, BABY_SPAWN = 87, ITEM_FISHED = 88, LIVING_DESTROY_BLOCK = 89,
        MOUSE = 90, PLAY_SOUND = 91, LOOT_TABLE_LOAD = 92, GUI_OPEN = 93, ITEM_TOOLTIP = 94, BREAK_SPEED = 95,
        HARVEST_CHECK = 96, BONEMEAL = 97, FILL_BUCKET = 98, POTION_APPLICABLE = 99, POTION_ADDED = 100,
        POTION_REMOVE = 101, POTION_EXPIRY = 102, FLYABLE_FALL = 103, SPECIAL_SPAWN = 104,
        // ADVANCEMENT (105): Advancements posts AdvancementEvent itself - never gated open
        POTION_BREW_PRE = 106, POTION_BREW_POST = 107,
        // CHUNK_DATA_LOAD / SAVE (108, 109), MISSING_MAPPINGS (110): ChunkData and Missing post them on their own path
        // 111 .. 172: the layer posts those events itself at the engine's call sites (never gated open)
        // [luasys] a Lua mod's FluidEvent (mods.h MOD_EV_FLUID_*; forge_ext.c checks the numbers): FluidEvents.post
        FLUID_MOTION = 173, FLUID_FILLING = 174, FLUID_DRAINING = 175, FLUID_SPILLED = 176,
        LAST = 176;

    /** what the handlers left: read back by forge_ext.c after Events.fireEx */
    static int outI0, outI1, outI2;
    static float outF0, outF1;
    static double outD0, outD1, outD2;
    /** the event's stack list as the handlers left it ({L: [stacks]} as NBT), or null when it has none */
    static byte[] outStacks;
    /** an explosion's blocks (x, y, z) and entity ids as the handlers left them, a tooltip's lines, a replacement
     *  string (another sound, a loot table's JSON); null when unchanged */
    static int[] outList, outEnts;
    static String[] outLines;
    static String outS1;

    /* ---- the gate ---------------------------------------------------------------------------------------- */

    /** each gated type's event classes: the type is wanted while any of them has a listener */
    private static final Class<?>[][] CLASSES = new Class<?>[LAST - LIVING_UPDATE + 1][];
    static {
        set(LIVING_UPDATE, LivingEvent.LivingUpdateEvent.class);
        set(LIVING_JUMP, LivingEvent.LivingJumpEvent.class);
        set(LIVING_FALL, net.minecraftforge.event.entity.living.LivingFallEvent.class);
        set(LIVING_DROPS, net.minecraftforge.event.entity.living.LivingDropsEvent.class,
            net.minecraftforge.event.entity.player.PlayerDropsEvent.class);
        set(LIVING_XP_DROP, net.minecraftforge.event.entity.living.LivingExperienceDropEvent.class);
        set(LIVING_SET_TARGET, net.minecraftforge.event.entity.living.LivingSetAttackTargetEvent.class);
        set(LIVING_HEAL, net.minecraftforge.event.entity.living.LivingHealEvent.class);
        set(LIVING_DAMAGE, net.minecraftforge.event.entity.living.LivingDamageEvent.class);
        set(LIVING_KNOCKBACK, net.minecraftforge.event.entity.living.LivingKnockBackEvent.class);
        set(STRUCK_BY_LIGHTNING, net.minecraftforge.event.entity.EntityStruckByLightningEvent.class);
        set(ENTITY_MOUNT, net.minecraftforge.event.entity.EntityMountEvent.class);
        set(TRAVEL_DIMENSION, net.minecraftforge.event.entity.EntityTravelToDimensionEvent.class);
        set(ITEM_TOSS, net.minecraftforge.event.entity.item.ItemTossEvent.class);
        set(ITEM_EXPIRE, net.minecraftforge.event.entity.item.ItemExpireEvent.class);
        set(ENTITY_INTERACT, net.minecraftforge.event.entity.player.PlayerInteractEvent.EntityInteract.class);
        set(BLOCK_CLICK, net.minecraftforge.event.entity.player.PlayerInteractEvent.LeftClickBlock.class);
        set(PLAYER_CLONE, net.minecraftforge.event.entity.player.PlayerEvent.Clone.class);
        set(START_TRACKING, net.minecraftforge.event.entity.player.PlayerEvent.StartTracking.class);
        set(STOP_TRACKING, net.minecraftforge.event.entity.player.PlayerEvent.StopTracking.class);
        set(PLAYER_SLEEP, net.minecraftforge.event.entity.player.PlayerSleepInBedEvent.class);
        set(PLAYER_WAKE, net.minecraftforge.event.entity.player.PlayerWakeUpEvent.class);
        set(PICKUP_XP, net.minecraftforge.event.entity.player.PlayerPickupXpEvent.class);
        set(HARVEST_DROPS, net.minecraftforge.event.world.BlockEvent.HarvestDropsEvent.class);
        set(CHUNK_LOAD, net.minecraftforge.event.world.ChunkEvent.Load.class);
        set(CHUNK_UNLOAD, net.minecraftforge.event.world.ChunkEvent.Unload.class);
        set(CROP_GROW_PRE, net.minecraftforge.event.world.BlockEvent.CropGrowEvent.Pre.class);
        set(CROP_GROW_POST, net.minecraftforge.event.world.BlockEvent.CropGrowEvent.Post.class);
        set(CHECK_SPAWN, net.minecraftforge.event.entity.living.LivingSpawnEvent.CheckSpawn.class);
        set(ALLOW_DESPAWN, net.minecraftforge.event.entity.living.LivingSpawnEvent.AllowDespawn.class);
        set(ENDER_TELEPORT, net.minecraftforge.event.entity.living.EnderTeleportEvent.class);
        set(EQUIPMENT_CHANGE, net.minecraftforge.event.entity.living.LivingEquipmentChangeEvent.class);
        set(NOTE_PLAY, net.minecraftforge.event.world.NoteBlockEvent.Play.class);
        set(FARMLAND_TRAMPLE, net.minecraftforge.event.world.BlockEvent.FarmlandTrampleEvent.class);
        set(CLIENT_CONNECT, net.minecraftforge.fml.common.network.FMLNetworkEvent.ClientConnectedToServerEvent.class);
        set(CLIENT_DISCONNECT, net.minecraftforge.fml.common.network.FMLNetworkEvent.ClientDisconnectionFromServerEvent.class);
        set(FOV_UPDATE, net.minecraftforge.client.event.FOVUpdateEvent.class);
        set(ENTITY_INTERACT_AT, net.minecraftforge.event.entity.player.PlayerInteractEvent.EntityInteractSpecific.class);
        set(PLAYER_SET_SPAWN, net.minecraftforge.event.entity.player.PlayerSetSpawnEvent.class);
        set(EXPLOSION_DETONATE, net.minecraftforge.event.world.ExplosionEvent.Detonate.class);
        set(NEIGHBOR_NOTIFY, net.minecraftforge.event.world.BlockEvent.NeighborNotifyEvent.class);
        set(CONTAINER_OPEN, net.minecraftforge.event.entity.player.PlayerContainerEvent.Open.class);
        set(CONTAINER_CLOSE, net.minecraftforge.event.entity.player.PlayerContainerEvent.Close.class);
        set(CLICK_EMPTY, net.minecraftforge.event.entity.player.PlayerInteractEvent.LeftClickEmpty.class,
            net.minecraftforge.event.entity.player.PlayerInteractEvent.RightClickEmpty.class);
        set(USE_HOE, net.minecraftforge.event.entity.player.UseHoeEvent.class);
        set(ARROW_NOCK, net.minecraftforge.event.entity.player.ArrowNockEvent.class);
        set(ARROW_LOOSE, net.minecraftforge.event.entity.player.ArrowLooseEvent.class);
        set(USE_ITEM_START, net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Start.class);
        set(USE_ITEM_TICK, net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Tick.class);
        set(USE_ITEM_STOP, net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Stop.class);
        set(USE_ITEM_FINISH, net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Finish.class);
        set(CRITICAL_HIT, net.minecraftforge.event.entity.player.CriticalHitEvent.class);
        set(SLEEP_TIME_CHECK, net.minecraftforge.event.entity.player.SleepingTimeCheckEvent.class);
        set(SLEEP_LOCATION_CHECK, net.minecraftforge.event.entity.player.SleepingLocationCheckEvent.class);
        set(LOOTING_LEVEL, net.minecraftforge.event.entity.living.LootingLevelEvent.class);
        set(ANVIL_UPDATE, net.minecraftforge.event.AnvilUpdateEvent.class);
        set(ANVIL_REPAIR, net.minecraftforge.event.entity.player.AnvilRepairEvent.class);
        set(PROJECTILE_IMPACT, net.minecraftforge.event.entity.ProjectileImpactEvent.class);
        set(ANIMAL_TAME, net.minecraftforge.event.entity.living.AnimalTameEvent.class);
        set(BABY_SPAWN, net.minecraftforge.event.entity.living.BabyEntitySpawnEvent.class);
        set(ITEM_FISHED, net.minecraftforge.event.entity.player.ItemFishedEvent.class);
        set(LIVING_DESTROY_BLOCK, net.minecraftforge.event.entity.living.LivingDestroyBlockEvent.class);
        set(MOUSE, net.minecraftforge.client.event.MouseEvent.class);
        set(PLAY_SOUND, net.minecraftforge.client.event.sound.PlaySoundEvent.class);
        set(LOOT_TABLE_LOAD, net.minecraftforge.event.LootTableLoadEvent.class);
        // GUI_OPEN: the layer posts GuiOpenEvent itself (game.c's g_forge_screen_open_hook) - never gated open
        set(ITEM_TOOLTIP, net.minecraftforge.event.entity.player.ItemTooltipEvent.class);
        set(BREAK_SPEED, net.minecraftforge.event.entity.player.PlayerEvent.BreakSpeed.class);
        set(HARVEST_CHECK, net.minecraftforge.event.entity.player.PlayerEvent.HarvestCheck.class);
        // BONEMEAL, FILL_BUCKET: the layer's own hooks post BonemealEvent and FillBucketEvent (Bridge) - never gated open
        set(POTION_APPLICABLE, net.minecraftforge.event.entity.living.PotionEvent.PotionApplicableEvent.class);
        set(POTION_ADDED, net.minecraftforge.event.entity.living.PotionEvent.PotionAddedEvent.class);
        set(POTION_REMOVE, net.minecraftforge.event.entity.living.PotionEvent.PotionRemoveEvent.class);
        set(POTION_EXPIRY, net.minecraftforge.event.entity.living.PotionEvent.PotionExpiryEvent.class);
        set(FLYABLE_FALL, net.minecraftforge.event.entity.player.PlayerFlyableFallEvent.class);
        set(SPECIAL_SPAWN, net.minecraftforge.event.entity.living.LivingSpawnEvent.SpecialSpawn.class);
        set(POTION_BREW_PRE, net.minecraftforge.event.brewing.PotionBrewEvent.Pre.class);
        set(POTION_BREW_POST, net.minecraftforge.event.brewing.PotionBrewEvent.Post.class);
        set(FLUID_MOTION, net.minecraftforge.fluids.FluidEvent.FluidMotionEvent.class);
        set(FLUID_FILLING, net.minecraftforge.fluids.FluidEvent.FluidFillingEvent.class);
        set(FLUID_DRAINING, net.minecraftforge.fluids.FluidEvent.FluidDrainingEvent.class);
        set(FLUID_SPILLED, net.minecraftforge.fluids.FluidEvent.FluidSpilledEvent.class);
    }
    private static void set(int type, Class<?>... c) { CLASSES[type - LIVING_UPDATE] = c; }

    private static int gateGeneration = Integer.MIN_VALUE;

    /** a flag per gated type (index type - LIVING_UPDATE), set when a Forge handler listens for it now; null when
     *  nothing changed since the last answer (forge_ext.c then keeps the gates as they are) */
    public static synchronized boolean[] gate() {
        int g = EventBus.sc_generation;
        if (g == gateGeneration) return null;
        gateGeneration = g;
        boolean[] m = new boolean[CLASSES.length];
        EventBus bus = MinecraftForge.EVENT_BUS;
        for (int i = 0; i < CLASSES.length; i++) {
            Class<?>[] cs = CLASSES[i];
            if (cs == null) continue;
            try {
                for (Class<?> c : cs) if (bus.hasListeners(c)) { m[i] = true; break; }
                // a mod's ISoundEventListener hears every sound, which comes to Java the PlaySoundEvent way
                if (i == PLAY_SOUND - LIVING_UPDATE && net.minecraft.client.audio.SoundHandler.sc_instance().sc_manager().sc_hasListeners()) m[i] = true;
            } catch (Throwable t) {
                Host.log(1, "forge: the listeners of " + cs[0].getName() + ": " + t);
            }
        }
        return m;
    }

    /* ---- stacks across the boundary ----------------------------------------------------------------------- */

    static List<ItemStack> readStacks(byte[] b) {
        List<ItemStack> out = new ArrayList<>();
        if (b == null || b.length == 0) return out;
        try {
            NBTTagCompound c = net.minecraft.nbt.CompressedStreamTools.read(
                new java.io.DataInputStream(new java.io.ByteArrayInputStream(b)));
            NBTTagList l = c.getTagList("L", 10);
            for (int i = 0; i < l.tagCount(); i++) out.add(new ItemStack(l.getCompoundTagAt(i)));
        } catch (Throwable t) {
            Host.log(1, "forge: reading an event's stacks: " + t);
        }
        return out;
    }

    static byte[] writeStacks(List<ItemStack> stacks) {
        try {
            NBTTagCompound c = new NBTTagCompound();
            NBTTagList l = new NBTTagList();
            for (ItemStack s : stacks) {
                NBTTagCompound t = new NBTTagCompound();
                if (s != null && !s.isEmpty()) s.writeToNBT(t);
                l.appendTag(t);
            }
            c.setTag("L", l);
            java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
            net.minecraft.nbt.CompressedStreamTools.write(c, new java.io.DataOutputStream(bo));
            return bo.toByteArray();
        } catch (Throwable t) {
            Host.log(1, "forge: writing an event's stacks: " + t);
            return null;
        }
    }

    private static boolean sim(Entity e) { return e != null && e.sc_sim; }

    private static IBlockState state(int legacyOrBs) { return Events.stateOf(legacyOrBs); }

    private static Event.Result result(int r) { return r > 0 ? Event.Result.ALLOW : r < 0 ? Event.Result.DENY : Event.Result.DEFAULT; }
    private static int result(Event.Result r) { return r == Event.Result.ALLOW ? 1 : r == Event.Result.DENY ? -1 : 0; }

    private static net.minecraft.inventory.EntityEquipmentSlot slot(int s) {
        EntityEquipmentSlot[] v = EntityEquipmentSlot.values();
        return s >= 0 && s < v.length ? v[s] : EntityEquipmentSlot.MAINHAND;
    }

    /* ---- the events --------------------------------------------------------------------------------------- */

    /** true when the event ends cancelled (Events.post's answer) */
    static boolean dispatch(int type, World w, boolean remote, int entity, int other, int x, int y, int z, int i0,
                            int i1, int i2, String s0, String s1, float f0, float f1, double d0, double d1, double d2,
                            byte[] stacks, int[] list, int[] ents, String[] lines) {
        outI0 = i0; outI1 = i1; outI2 = i2; outF0 = f0; outF1 = f1; outD0 = d0; outD1 = d1; outD2 = d2; outStacks = null;
        outList = null; outEnts = null; outLines = null; outS1 = null;
        if (type >= CLIENT_CONNECT) return dispatchMore(type, w, remote, entity, other, x, y, z, i0, i1, i2, s0, s1, f0, f1,
                                                        d0, d1, d2, stacks, list, ents, lines);
        if (w == null) return false;
        Entity e = entity >= 0 && type != PLAYER_CLONE ? Peers.view(w, entity) : null;
        Entity o = other >= 0 ? Peers.view(w, other) : null;
        switch (type) {
        case LIVING_UPDATE:
            if (!(e instanceof EntityLivingBase) || e instanceof EntityPlayer || sim(e)) return false;
            return Events.post(new LivingEvent.LivingUpdateEvent((EntityLivingBase) e));
        case LIVING_JUMP:
            if (!(e instanceof EntityLivingBase) || sim(e)) return false;
            Events.post(new LivingEvent.LivingJumpEvent((EntityLivingBase) e));
            return false;
        case LIVING_FALL: {
            if (!(e instanceof EntityLivingBase)) return false;
            net.minecraftforge.event.entity.living.LivingFallEvent ev =
                new net.minecraftforge.event.entity.living.LivingFallEvent((EntityLivingBase) e, f0, f1);
            boolean c = Events.post(ev);
            outF0 = ev.getDistance();
            outF1 = ev.getDamageMultiplier();
            return c;
        }
        case LIVING_DROPS: {
            if (!(e instanceof EntityLivingBase) || sim(e)) return false;
            List<EntityItem> drops = new ArrayList<>();
            for (ItemStack s : readStacks(stacks)) drops.add(new EntityItem(w, e.posX, e.posY, e.posZ, s));
            net.minecraft.util.DamageSource ds = Damage.of(s0 == null ? "generic" : s0, null, o, 0);
            net.minecraftforge.event.entity.living.LivingDropsEvent ev = e instanceof EntityPlayer
                ? new net.minecraftforge.event.entity.player.PlayerDropsEvent((EntityPlayer) e, ds, drops, i1 != 0)
                : new net.minecraftforge.event.entity.living.LivingDropsEvent((EntityLivingBase) e, ds, drops, i0, i1 != 0);
            boolean c = Events.post(ev);
            List<ItemStack> left = new ArrayList<>();
            for (EntityItem it : ev.getDrops()) if (it != null) left.add(it.getItem());
            outStacks = writeStacks(left);
            return c;
        }
        case LIVING_XP_DROP: {
            if (!(e instanceof EntityLivingBase)) return false;
            net.minecraftforge.event.entity.living.LivingExperienceDropEvent ev =
                new net.minecraftforge.event.entity.living.LivingExperienceDropEvent((EntityLivingBase) e,
                    o instanceof EntityPlayer ? (EntityPlayer) o : null, i1);
            ev.setDroppedExperience(i0);
            boolean c = Events.post(ev);
            outI0 = ev.getDroppedExperience();
            return c;
        }
        case LIVING_SET_TARGET:
            if (!(e instanceof EntityLivingBase) || sim(e)) return false;
            Events.post(new net.minecraftforge.event.entity.living.LivingSetAttackTargetEvent((EntityLivingBase) e,
                o instanceof EntityLivingBase ? (EntityLivingBase) o : null));
            return false;
        case LIVING_HEAL: {
            if (!(e instanceof EntityLivingBase)) return false;
            net.minecraftforge.event.entity.living.LivingHealEvent ev =
                new net.minecraftforge.event.entity.living.LivingHealEvent((EntityLivingBase) e, f0);
            boolean c = Events.post(ev);
            outF0 = ev.getAmount();
            return c;
        }
        case LIVING_DAMAGE: {
            if (!(e instanceof EntityLivingBase)) return false;
            net.minecraftforge.event.entity.living.LivingDamageEvent ev =
                new net.minecraftforge.event.entity.living.LivingDamageEvent((EntityLivingBase) e,
                    Damage.of(s0 == null ? "generic" : s0, null, o, 0), f0);
            boolean c = Events.post(ev);
            outF0 = ev.getAmount();
            return c;
        }
        case LIVING_KNOCKBACK: {
            if (!(e instanceof EntityLivingBase)) return false;
            net.minecraftforge.event.entity.living.LivingKnockBackEvent ev =
                new net.minecraftforge.event.entity.living.LivingKnockBackEvent((EntityLivingBase) e, o, f0, d0, d1);
            boolean c = Events.post(ev);
            outF0 = ev.getStrength();
            outD0 = ev.getRatioX();
            outD1 = ev.getRatioZ();
            return c;
        }
        case STRUCK_BY_LIGHTNING:
            if (e == null || !(o instanceof net.minecraft.entity.effect.EntityLightningBolt)) return false;
            return Events.post(new net.minecraftforge.event.entity.EntityStruckByLightningEvent(e,
                (net.minecraft.entity.effect.EntityLightningBolt) o));
        case ENTITY_MOUNT:
            if (e == null || o == null) return false;
            return Events.post(new net.minecraftforge.event.entity.EntityMountEvent(e, o, w, i0 != 0));
        case TRAVEL_DIMENSION:
            if (e == null) return false;
            return Events.post(new net.minecraftforge.event.entity.EntityTravelToDimensionEvent(e, i0));
        case ITEM_TOSS:
            if (!(e instanceof EntityItem) || !(o instanceof EntityPlayer)) return false;
            return Events.post(new net.minecraftforge.event.entity.item.ItemTossEvent((EntityItem) e, (EntityPlayer) o));
        case ITEM_EXPIRE: {
            if (!(e instanceof EntityItem)) return false;
            ItemStack st = ((EntityItem) e).getItem();
            int life = i0;
            try { if (!st.isEmpty()) life = st.getItem().getEntityLifespan(st, w); } catch (Throwable ignored) { /* 6000 */ }
            net.minecraftforge.event.entity.item.ItemExpireEvent ev =
                new net.minecraftforge.event.entity.item.ItemExpireEvent((EntityItem) e, life);
            boolean c = Events.post(ev);
            outI0 = ev.getExtraLife();
            return c;
        }
        case ENTITY_INTERACT:
            if (!(e instanceof EntityPlayer) || o == null) return false;
            return Events.post(new net.minecraftforge.event.entity.player.PlayerInteractEvent.EntityInteract((EntityPlayer) e,
                i0 != 0 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND, o));
        case BLOCK_CLICK: {
            if (!(e instanceof EntityPlayer)) return false;
            EnumFacing face = i0 >= 0 && i0 < 6 ? EnumFacing.byIndex(i0) : EnumFacing.UP;
            net.minecraftforge.event.entity.player.PlayerInteractEvent.LeftClickBlock ev =
                new net.minecraftforge.event.entity.player.PlayerInteractEvent.LeftClickBlock((EntityPlayer) e,
                    new BlockPos(x, y, z), face, new Vec3d(x + 0.5, y + 0.5, z + 0.5));
            boolean c = Events.post(ev);
            int d = 0;
            if (ev.getUseBlock() == Event.Result.DENY) d |= 1;
            if (ev.getUseItem() == Event.Result.DENY) d |= 2;
            Events.deny(d);
            return c;
        }
        case PLAYER_CLONE: {
            if (w.isRemote) return false;
            EntityPlayer[] pr = Peers.renewPlayer(w, entity);
            if (pr[0] == null) return false;
            Events.post(new net.minecraftforge.event.entity.player.PlayerEvent.Clone(pr[0], pr[1] != null ? pr[1] : pr[0], i0 != 0));
            return false;
        }
        case START_TRACKING:
        case STOP_TRACKING:
            if (!(e instanceof EntityPlayer) || o == null) return false;
            Events.post(type == START_TRACKING
                ? new net.minecraftforge.event.entity.player.PlayerEvent.StartTracking((EntityPlayer) e, o)
                : new net.minecraftforge.event.entity.player.PlayerEvent.StopTracking((EntityPlayer) e, o));
            return false;
        case PLAYER_SLEEP: {
            if (!(e instanceof EntityPlayer)) return false;
            net.minecraftforge.event.entity.player.PlayerSleepInBedEvent ev =
                new net.minecraftforge.event.entity.player.PlayerSleepInBedEvent((EntityPlayer) e, new BlockPos(x, y, z));
            Events.post(ev);
            outI0 = ev.getResultStatus() == null ? 0 : ev.getResultStatus().ordinal() + 1;
            return false;
        }
        case PLAYER_WAKE:
            if (!(e instanceof EntityPlayer)) return false;
            Events.post(new net.minecraftforge.event.entity.player.PlayerWakeUpEvent((EntityPlayer) e, i0 != 0, i1 != 0, i2 != 0));
            return false;
        case PICKUP_XP:
            if (!(e instanceof EntityPlayer) || !(o instanceof net.minecraft.entity.item.EntityXPOrb)) return false;
            return Events.post(new net.minecraftforge.event.entity.player.PlayerPickupXpEvent((EntityPlayer) e,
                (net.minecraft.entity.item.EntityXPOrb) o));
        case HARVEST_DROPS: {
            List<ItemStack> drops = readStacks(stacks);
            net.minecraftforge.event.world.BlockEvent.HarvestDropsEvent ev =
                new net.minecraftforge.event.world.BlockEvent.HarvestDropsEvent(w, new BlockPos(x, y, z), state(i0), i1, f0,
                    drops, e instanceof EntityPlayer ? (EntityPlayer) e : null, i2 != 0);
            Events.post(ev);
            outF0 = ev.getDropChance();
            outStacks = writeStacks(ev.getDrops());
            return false;
        }
        case CHUNK_LOAD:
        case CHUNK_UNLOAD: {
            net.minecraft.world.chunk.Chunk ch = w.getChunk(x, z);
            if (ch == null) return false;
            Events.post(type == CHUNK_LOAD ? new net.minecraftforge.event.world.ChunkEvent.Load(ch)
                                           : new net.minecraftforge.event.world.ChunkEvent.Unload(ch));
            return false;
        }
        case CROP_GROW_PRE: {
            net.minecraftforge.event.world.BlockEvent.CropGrowEvent.Pre ev =
                new net.minecraftforge.event.world.BlockEvent.CropGrowEvent.Pre(w, new BlockPos(x, y, z), state(i0));
            ev.setResult(result(i1));
            Events.post(ev);
            outI1 = result(ev.getResult());
            return false;
        }
        case CROP_GROW_POST:
            Events.post(new net.minecraftforge.event.world.BlockEvent.CropGrowEvent.Post(w, new BlockPos(x, y, z), state(i0), state(i1)));
            return false;
        case CHECK_SPAWN: {
            Entity v = e != null ? e : unbound(w, s0, d0, d1, d2);
            if (!(v instanceof EntityLiving)) return false;
            net.minecraftforge.event.entity.living.LivingSpawnEvent.CheckSpawn ev =
                new net.minecraftforge.event.entity.living.LivingSpawnEvent.CheckSpawn((EntityLiving) v, w, (float) d0,
                    (float) d1, (float) d2, i0 != 0);
            ev.setResult(result(i1));
            Events.post(ev);
            outI1 = result(ev.getResult());
            return false;
        }
        case ALLOW_DESPAWN: {
            if (!(e instanceof EntityLiving)) return false;
            net.minecraftforge.event.entity.living.LivingSpawnEvent.AllowDespawn ev =
                new net.minecraftforge.event.entity.living.LivingSpawnEvent.AllowDespawn((EntityLiving) e);
            ev.setResult(result(i1));
            Events.post(ev);
            outI1 = result(ev.getResult());
            return false;
        }
        case ENDER_TELEPORT: {
            if (!(e instanceof EntityLivingBase)) return false;
            net.minecraftforge.event.entity.living.EnderTeleportEvent ev =
                new net.minecraftforge.event.entity.living.EnderTeleportEvent((EntityLivingBase) e, d0, d1, d2, f0);
            boolean c = Events.post(ev);
            outD0 = ev.getTargetX(); outD1 = ev.getTargetY(); outD2 = ev.getTargetZ();
            outF0 = ev.getAttackDamage();
            return c;
        }
        case EQUIPMENT_CHANGE: {
            if (!(e instanceof EntityLivingBase)) return false;
            List<ItemStack> two = readStacks(stacks);
            ItemStack from = two.size() > 0 ? two.get(0) : ItemStack.EMPTY, to = two.size() > 1 ? two.get(1) : ItemStack.EMPTY;
            Events.post(new net.minecraftforge.event.entity.living.LivingEquipmentChangeEvent((EntityLivingBase) e, slot(i0), from, to));
            return false;
        }
        case NOTE_PLAY: {
            net.minecraftforge.event.world.NoteBlockEvent.Play ev =
                new net.minecraftforge.event.world.NoteBlockEvent.Play(w, new BlockPos(x, y, z), state(i2), i1, i0);
            boolean c = Events.post(ev);
            outI0 = ev.getInstrument().ordinal();
            outI1 = ev.getVanillaNoteId();
            return c;
        }
        case FARMLAND_TRAMPLE:
            return Events.post(new net.minecraftforge.event.world.BlockEvent.FarmlandTrampleEvent(w, new BlockPos(x, y, z),
                w.getBlockState(new BlockPos(x, y, z)), f0, e));
        default:
            return false;
        }
    }

    /** a Forge mod's item: its use and tooltip events are its Java's own (Items), not posted again from the engine */
    private static boolean forgeItem(ItemStack s) {
        if (s == null || s.isEmpty()) return false;
        net.minecraft.item.Item it = s.getItem();
        if (it instanceof EngineThings.Proxy) return false;              // a Lua mod's item's stand-in
        if (it instanceof net.minecraft.item.ItemBlock && ((net.minecraft.item.ItemBlock) it).getBlock() instanceof EngineThings.Proxy) return false;
        return it.getRegistryName() != null && !"minecraft".equals(it.getRegistryName().getNamespace());
    }

    private static ItemStack stackAt(List<ItemStack> l, int i) { return i < l.size() ? l.get(i) : ItemStack.EMPTY; }

    private static net.minecraft.inventory.Container containerOf(EntityPlayer p) {
        return p.openContainer != null ? p.openContainer : p.inventoryContainer;
    }

    private static java.lang.reflect.Field lootGson;

    private static boolean dispatchMore(int type, World w, boolean remote, int entity, int other, int x, int y, int z,
                                        int i0, int i1, int i2, String s0, String s1, float f0, float f1, double d0,
                                        double d1, double d2, byte[] stacks, int[] list, int[] ents, String[] lines) {
        Entity e = entity >= 0 ? Peers.view(w, entity) : null;
        Entity o = other >= 0 ? Peers.view(w, other) : null;
        switch (type) {
        case CLIENT_CONNECT:
        case CLIENT_DISCONNECT: {
            net.minecraft.network.NetworkManager nm = Net.clientHandler().getNetworkManager();
            Events.post(type == CLIENT_CONNECT
                ? new net.minecraftforge.fml.common.network.FMLNetworkEvent.ClientConnectedToServerEvent(nm, i1 != 0 ? "MODDED" : "VANILLA")
                : new net.minecraftforge.fml.common.network.FMLNetworkEvent.ClientDisconnectionFromServerEvent(nm));
            return false;
        }
        case FOV_UPDATE: {
            if (!(e instanceof EntityPlayer)) return false;
            net.minecraftforge.client.event.FOVUpdateEvent ev = new net.minecraftforge.client.event.FOVUpdateEvent((EntityPlayer) e, f0);
            Events.post(ev);
            outF1 = ev.getNewfov();
            return false;
        }
        case ENTITY_INTERACT_AT:
            if (!(e instanceof EntityPlayer) || o == null) return false;
            return Events.post(new net.minecraftforge.event.entity.player.PlayerInteractEvent.EntityInteractSpecific((EntityPlayer) e,
                i0 != 0 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND, o, new Vec3d(d0, d1, d2)));
        case PLAYER_SET_SPAWN:
            if (!(e instanceof EntityPlayer)) return false;
            return Events.post(new net.minecraftforge.event.entity.player.PlayerSetSpawnEvent((EntityPlayer) e,
                i2 != 0 ? new BlockPos(x, y, z) : null, i0 != 0));
        case EXPLOSION_DETONATE: {
            net.minecraft.world.Explosion ex = new net.minecraft.world.Explosion(w, e, d0, d1, d2, f0, false, true);
            List<BlockPos> blocks = ex.getAffectedBlockPositions();
            for (int i = 0; list != null && i + 2 < list.length; i += 3) blocks.add(new BlockPos(list[i], list[i + 1], list[i + 2]));
            List<Entity> victims = new ArrayList<>();
            for (int i = 0; ents != null && i < ents.length; i++) { Entity v = Peers.view(w, ents[i]); if (v != null) victims.add(v); }
            Events.post(new net.minecraftforge.event.world.ExplosionEvent.Detonate(w, ex, victims));
            int[] ob = new int[blocks.size() * 3];
            for (int i = 0; i < blocks.size(); i++) { BlockPos p = blocks.get(i); ob[i * 3] = p.getX(); ob[i * 3 + 1] = p.getY(); ob[i * 3 + 2] = p.getZ(); }
            outList = ob;
            int[] oe = new int[victims.size()];
            for (int i = 0; i < oe.length; i++) oe[i] = victims.get(i).sc_id;
            outEnts = oe;
            return false;
        }
        case NEIGHBOR_NOTIFY: {
            java.util.EnumSet<EnumFacing> sides = java.util.EnumSet.noneOf(EnumFacing.class);
            for (EnumFacing f : EnumFacing.values()) if ((i1 & (1 << f.getIndex())) != 0) sides.add(f);
            return Events.post(new net.minecraftforge.event.world.BlockEvent.NeighborNotifyEvent(w, new BlockPos(x, y, z),
                state(i0), sides, i2 != 0));
        }
        case CONTAINER_OPEN:
        case CONTAINER_CLOSE:
            if (!(e instanceof EntityPlayer)) return false;
            Events.post(type == CONTAINER_OPEN
                ? new net.minecraftforge.event.entity.player.PlayerContainerEvent.Open((EntityPlayer) e, containerOf((EntityPlayer) e))
                : new net.minecraftforge.event.entity.player.PlayerContainerEvent.Close((EntityPlayer) e, containerOf((EntityPlayer) e)));
            return false;
        case CLICK_EMPTY:
            if (!(e instanceof EntityPlayer)) return false;
            Events.post(i0 == 0 ? new net.minecraftforge.event.entity.player.PlayerInteractEvent.LeftClickEmpty((EntityPlayer) e)
                : new net.minecraftforge.event.entity.player.PlayerInteractEvent.RightClickEmpty((EntityPlayer) e,
                    i1 != 0 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND));
            return false;
        case USE_HOE: {
            if (!(e instanceof EntityPlayer)) return false;
            net.minecraftforge.event.entity.player.UseHoeEvent ev = new net.minecraftforge.event.entity.player.UseHoeEvent(
                (EntityPlayer) e, stackAt(readStacks(stacks), 0), w, new BlockPos(x, y, z));
            boolean c = Events.post(ev);
            outI0 = ev.getResult() == Event.Result.ALLOW ? 1 : 0;
            return c;
        }
        case ARROW_NOCK: {
            if (!(e instanceof EntityPlayer)) return false;
            net.minecraftforge.event.entity.player.ArrowNockEvent ev = new net.minecraftforge.event.entity.player.ArrowNockEvent(
                (EntityPlayer) e, stackAt(readStacks(stacks), 0), i0 != 0 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND, w, i1 != 0);
            Events.post(ev);
            net.minecraft.util.ActionResult<ItemStack> a = ev.getAction();
            outI2 = a == null ? 0 : a.getType() == net.minecraft.util.EnumActionResult.SUCCESS ? 1 : -1;
            return false;
        }
        case ARROW_LOOSE: {
            if (!(e instanceof EntityPlayer)) return false;
            net.minecraftforge.event.entity.player.ArrowLooseEvent ev = new net.minecraftforge.event.entity.player.ArrowLooseEvent(
                (EntityPlayer) e, stackAt(readStacks(stacks), 0), w, i0, i1 != 0);
            boolean c = Events.post(ev);
            outI0 = ev.getCharge();
            return c;
        }
        case USE_ITEM_START: case USE_ITEM_TICK: case USE_ITEM_STOP: case USE_ITEM_FINISH: {
            if (!(e instanceof EntityLivingBase)) return false;
            List<ItemStack> st = readStacks(stacks);
            ItemStack item = stackAt(st, 0);
            if (forgeItem(item)) return false;
            EntityLivingBase le = (EntityLivingBase) e;
            net.minecraftforge.event.entity.living.LivingEntityUseItemEvent ev =
                type == USE_ITEM_START ? new net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Start(le, item, i0)
                : type == USE_ITEM_TICK ? new net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Tick(le, item, i0)
                : type == USE_ITEM_STOP ? new net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Stop(le, item, i0)
                : new net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Finish(le, item, 0, stackAt(st, 1));
            boolean c = Events.post(ev);
            outI0 = ev.getDuration();
            if (type == USE_ITEM_FINISH) {
                List<ItemStack> two = new ArrayList<>();
                two.add(item);
                two.add(((net.minecraftforge.event.entity.living.LivingEntityUseItemEvent.Finish) ev).getResultStack());
                outStacks = writeStacks(two);
            }
            return c;
        }
        case CRITICAL_HIT: {
            if (!(e instanceof EntityPlayer) || o == null) return false;
            net.minecraftforge.event.entity.player.CriticalHitEvent ev =
                new net.minecraftforge.event.entity.player.CriticalHitEvent((EntityPlayer) e, o, f0, i0 != 0);
            Events.post(ev);
            outI1 = result(ev.getResult());
            outF0 = ev.getDamageModifier();
            return false;
        }
        case SLEEP_TIME_CHECK:
        case SLEEP_LOCATION_CHECK: {
            if (!(e instanceof EntityPlayer)) return false;
            Event ev = type == SLEEP_TIME_CHECK
                ? new net.minecraftforge.event.entity.player.SleepingTimeCheckEvent((EntityPlayer) e, new BlockPos(x, y, z))
                : new net.minecraftforge.event.entity.player.SleepingLocationCheckEvent((EntityPlayer) e, new BlockPos(x, y, z));
            Events.post(ev);
            outI1 = result(ev.getResult());
            return false;
        }
        case LOOTING_LEVEL: {
            if (!(e instanceof EntityLivingBase)) return false;
            net.minecraftforge.event.entity.living.LootingLevelEvent ev = new net.minecraftforge.event.entity.living.LootingLevelEvent(
                (EntityLivingBase) e, Damage.of(s0 == null ? "generic" : s0, null, o, 0), i0);
            Events.post(ev);
            outI0 = ev.getLootingLevel();
            return false;
        }
        case ANVIL_UPDATE: {
            List<ItemStack> st = readStacks(stacks);
            net.minecraftforge.event.AnvilUpdateEvent ev = new net.minecraftforge.event.AnvilUpdateEvent(stackAt(st, 0), stackAt(st, 1), s0, i0);
            boolean c = Events.post(ev);
            List<ItemStack> out = new ArrayList<>();
            out.add(stackAt(st, 0)); out.add(stackAt(st, 1)); out.add(ev.getOutput());
            outStacks = writeStacks(out);
            outI0 = ev.getCost();
            outI1 = ev.getMaterialCost();
            return c;
        }
        case ANVIL_REPAIR: {
            if (!(e instanceof EntityPlayer)) return false;
            List<ItemStack> st = readStacks(stacks);
            net.minecraftforge.event.entity.player.AnvilRepairEvent ev = new net.minecraftforge.event.entity.player.AnvilRepairEvent(
                (EntityPlayer) e, stackAt(st, 0), stackAt(st, 1), stackAt(st, 2));
            ev.setBreakChance(f0);
            Events.post(ev);
            outF0 = ev.getBreakChance();
            return false;
        }
        case PROJECTILE_IMPACT: {
            if (e == null) return false;
            net.minecraft.util.math.RayTraceResult hit = i0 == 2 && o != null ? new net.minecraft.util.math.RayTraceResult(o)
                : new net.minecraft.util.math.RayTraceResult(new Vec3d(x + 0.5, y + 0.5, z + 0.5), EnumFacing.UP, new BlockPos(x, y, z));
            net.minecraftforge.event.entity.ProjectileImpactEvent ev =
                e instanceof net.minecraft.entity.projectile.EntityArrow ? new net.minecraftforge.event.entity.ProjectileImpactEvent.Arrow((net.minecraft.entity.projectile.EntityArrow) e, hit)
                : e instanceof net.minecraft.entity.projectile.EntityFireball ? new net.minecraftforge.event.entity.ProjectileImpactEvent.Fireball((net.minecraft.entity.projectile.EntityFireball) e, hit)
                : e instanceof net.minecraft.entity.projectile.EntityThrowable ? new net.minecraftforge.event.entity.ProjectileImpactEvent.Throwable((net.minecraft.entity.projectile.EntityThrowable) e, hit)
                : new net.minecraftforge.event.entity.ProjectileImpactEvent(e, hit);
            return Events.post(ev);
        }
        case ANIMAL_TAME:
            if (!(e instanceof net.minecraft.entity.passive.EntityAnimal) || !(o instanceof EntityPlayer)) return false;
            return Events.post(new net.minecraftforge.event.entity.living.AnimalTameEvent((net.minecraft.entity.passive.EntityAnimal) e, (EntityPlayer) o));
        case BABY_SPAWN: {
            // [fgmisc] EntityAIMate.spawnBaby / EntityAIVillagerMate.giveBirth: the child the parents made (not in the
            // world yet, found by its id as the engine's pending entity) is the event's; the one it ends with is born
            if (!(e instanceof EntityLiving) || !(o instanceof EntityLiving)) return false;
            Entity made = i0 >= 0 ? Peers.view(w, i0) : null;
            net.minecraft.entity.EntityAgeable child = made instanceof net.minecraft.entity.EntityAgeable ? (net.minecraft.entity.EntityAgeable) made : null;
            net.minecraftforge.event.entity.living.BabyEntitySpawnEvent ev =
                new net.minecraftforge.event.entity.living.BabyEntitySpawnEvent((EntityLiving) e, (EntityLiving) o, child);
            boolean c = Events.post(ev);
            net.minecraft.entity.EntityAgeable now = ev.getChild();
            if (now == child) outI0 = child != null ? i0 : -1;
            else if (now == null || c) outI0 = -1;
            else if (now.sc_bound) outI0 = now.sc_id;   // an entity already in a world: born as it is
            else {
                // a child of the handler's own: spawnBaby's setGrowingAge(-24000) and setLocationAndAngles, then
                // spawnEntity, and the engine goes on with it (its stats, the parents' xp)
                now.setGrowingAge(-24000);
                now.setLocationAndAngles(e.posX, e.posY, e.posZ, 0.0F, 0.0F);
                outI0 = w.spawnEntity(now) && now.sc_bound ? now.sc_id : -1;
            }
            return c;
        }
        case ITEM_FISHED: {
            if (!(e instanceof net.minecraft.entity.projectile.EntityFishHook)) return false;
            net.minecraftforge.event.entity.player.ItemFishedEvent ev = new net.minecraftforge.event.entity.player.ItemFishedEvent(
                readStacks(stacks), i0, (net.minecraft.entity.projectile.EntityFishHook) e);
            boolean c = Events.post(ev);
            outI0 = ev.getRodDamage();
            return c;
        }
        case LIVING_DESTROY_BLOCK:
            if (!(e instanceof EntityLivingBase)) return false;
            return Events.post(new net.minecraftforge.event.entity.living.LivingDestroyBlockEvent((EntityLivingBase) e,
                new BlockPos(x, y, z), state(i0)));
        case MOUSE: {
            int[] m = Engine.mouse();
            org.lwjgl.input.Mouse.sc_event(i0, i1 != 0, m != null && m.length > 1 ? m[0] : 0, m != null && m.length > 1 ? m[1] : 0, i2 * 120);
            return Events.post(new net.minecraftforge.client.event.MouseEvent());
        }
        case PLAY_SOUND: {
            net.minecraft.util.SoundEvent se = net.minecraft.util.SoundEvent.REGISTRY.getObject(new net.minecraft.util.ResourceLocation(s0));
            if (se == null) return false;
            net.minecraft.util.SoundCategory[] cats = net.minecraft.util.SoundCategory.values();
            net.minecraft.client.audio.ISound snd = new net.minecraft.client.audio.PositionedSoundRecord(se,
                i0 >= 0 && i0 < cats.length ? cats[i0] : net.minecraft.util.SoundCategory.MASTER, f0, f1, (float) d0, (float) d1, (float) d2);
            net.minecraftforge.client.event.sound.PlaySoundEvent ev = new net.minecraftforge.client.event.sound.PlaySoundEvent(null, snd);
            Events.post(ev);
            net.minecraft.client.audio.ISound r = ev.getResultSound();
            if (r == null) return true;
            // the mods' ISoundEventListeners hear the engine's sounds too (SoundManager.playSound tells them of all)
            net.minecraft.client.audio.SoundHandler.sc_instance().sc_manager().sc_engineSound(r);
            if (r != snd) outS1 = r.getSoundLocation().toString();
            return false;
        }
        case LOOT_TABLE_LOAD: {
            try {
                if (lootGson == null) {
                    for (String n : new String[] {"field_186526_b", "GSON_INSTANCE"}) {
                        try { lootGson = net.minecraft.world.storage.loot.LootTableManager.class.getDeclaredField(n); break; }
                        catch (NoSuchFieldException ignored) { /* the other name */ }
                    }
                    if (lootGson != null) lootGson.setAccessible(true);
                }
                com.google.gson.Gson gson = (com.google.gson.Gson) lootGson.get(null);
                World ow = Peers.world(0, false);
                net.minecraft.world.storage.loot.LootTableManager mgr = ow == null ? null : ow.getLootTableManager();
                net.minecraft.util.ResourceLocation name = new net.minecraft.util.ResourceLocation(s0);
                // ForgeHooks.loadLootTable: Forge's own deserialisation (named pools) and its LootTableLoadEvent - once
                // as a custom table, which posts no event, for the table as it was
                net.minecraft.world.storage.loot.LootTable before = net.minecraftforge.common.ForgeHooks.loadLootTable(gson, name, s1, true, mgr);
                String was = before == null ? "" : gson.toJson(before);
                net.minecraft.world.storage.loot.LootTable t = net.minecraftforge.common.ForgeHooks.loadLootTable(gson, name, s1, false, mgr);
                if (t == null || t == net.minecraft.world.storage.loot.LootTable.EMPTY_LOOT_TABLE) return true;
                String now = gson.toJson(t);
                if (!now.equals(was)) outS1 = now;
            } catch (Throwable th) {
                Host.log(1, "forge: LootTableLoadEvent for " + s0 + ": " + th);
            }
            return false;
        }
        case BREAK_SPEED: {
            if (!(e instanceof EntityPlayer)) return false;
            net.minecraftforge.event.entity.player.PlayerEvent.BreakSpeed ev = new net.minecraftforge.event.entity.player.PlayerEvent.BreakSpeed(
                (EntityPlayer) e, state(i0), f0, new BlockPos(x, y, z));
            boolean c = Events.post(ev);
            outF1 = ev.getNewSpeed();
            return c;
        }
        case HARVEST_CHECK: {
            if (!(e instanceof EntityPlayer)) return false;
            net.minecraftforge.event.entity.player.PlayerEvent.HarvestCheck ev = new net.minecraftforge.event.entity.player.PlayerEvent.HarvestCheck(
                (EntityPlayer) e, state(i0), i1 != 0);
            Events.post(ev);
            outI1 = ev.canHarvest() ? 1 : 0;
            return false;
        }
        case ITEM_TOOLTIP: {
            List<ItemStack> st = readStacks(stacks);
            ItemStack s = stackAt(st, 0);
            if (s.isEmpty() || forgeItem(s)) return false;
            List<String> l = new ArrayList<>();
            String name = s.getDisplayName();
            l.add(name);
            if (lines != null) java.util.Collections.addAll(l, lines);
            Events.post(new net.minecraftforge.event.entity.player.ItemTooltipEvent(s, e instanceof EntityPlayer ? (EntityPlayer) e : null, l,
                i0 != 0 ? net.minecraft.client.util.ITooltipFlag.TooltipFlags.ADVANCED : net.minecraft.client.util.ITooltipFlag.TooltipFlags.NORMAL));
            if (!l.isEmpty() && name.equals(l.get(0))) l.remove(0);
            outLines = l.toArray(new String[0]);
            return false;
        }
        case POTION_APPLICABLE: case POTION_ADDED: case POTION_REMOVE: case POTION_EXPIRY: {
            if (!(e instanceof EntityLivingBase) || sim(e)) return false;
            net.minecraft.potion.Potion p = net.minecraft.potion.Potion.getPotionById(i0);
            if (p == null) return false;
            EntityLivingBase l = (EntityLivingBase) e;
            if (type == POTION_APPLICABLE) {
                net.minecraftforge.event.entity.living.PotionEvent.PotionApplicableEvent ev =
                    new net.minecraftforge.event.entity.living.PotionEvent.PotionApplicableEvent(l,
                        new net.minecraft.potion.PotionEffect(p, x, i2));
                ev.setResult(result(i1));
                Events.post(ev);
                outI1 = result(ev.getResult());
                return false;
            }
            net.minecraft.potion.PotionEffect now = new net.minecraft.potion.PotionEffect(p, i1, i2);
            if (type == POTION_ADDED)
                return Events.post(new net.minecraftforge.event.entity.living.PotionEvent.PotionAddedEvent(l,
                    x != 0 ? new net.minecraft.potion.PotionEffect(p, z, y) : null, now));
            if (type == POTION_REMOVE)
                return Events.post(new net.minecraftforge.event.entity.living.PotionEvent.PotionRemoveEvent(l, now));
            return Events.post(new net.minecraftforge.event.entity.living.PotionEvent.PotionExpiryEvent(l, now));
        }
        case FLYABLE_FALL:
            if (!(e instanceof EntityPlayer)) return false;
            Events.post(new net.minecraftforge.event.entity.player.PlayerFlyableFallEvent((EntityPlayer) e, f0, f1));
            return false;
        case FLUID_MOTION: case FLUID_FILLING: case FLUID_DRAINING: case FLUID_SPILLED:
            // [luasys] f0 = 1: a Java mod's FluidTank posted it on this bus already (FluidEvents.Listener)
            if (f0 != 0 || w == null) return false;
            FluidEvents.post(type - FLUID_MOTION, w, x, y, z, s0, i0, s1, i1);
            return false;
        case POTION_BREW_PRE: case POTION_BREW_POST: {
            // [r4] TileEntityBrewingStand.brewPotions: ForgeEventFactory.onPotionAttemptBrew(brewingItemStacks) before
            // (cancelled: nothing brews) and onPotionBrewed after, over the stand's five slots, which a handler sets
            List<ItemStack> in = readStacks(stacks);
            net.minecraft.util.NonNullList<ItemStack> slots = net.minecraft.util.NonNullList.withSize(5, ItemStack.EMPTY);
            for (int i = 0; i < 5 && i < in.size(); i++) slots.set(i, in.get(i));
            boolean c = type == POTION_BREW_PRE
                ? Events.post(new net.minecraftforge.event.brewing.PotionBrewEvent.Pre(slots))
                : Events.post(new net.minecraftforge.event.brewing.PotionBrewEvent.Post(slots));
            outStacks = writeStacks(slots);
            return c;
        }
        case SPECIAL_SPAWN: {
            Entity v = e != null ? e : unbound(w, s0, d0, d1, d2);
            if (!(v instanceof EntityLiving)) return false;
            return Events.post(new net.minecraftforge.event.entity.living.LivingSpawnEvent.SpecialSpawn((EntityLiving) v, w,
                (float) d0, (float) d1, (float) d2, null));
        }
        default:
            return false;
        }
    }

    /** a mob the engine made and has not put in the world yet (a natural spawn being checked): an unbound object of
     *  its type's class at that place, as Forge's CheckSpawn hands it over */
    private static Entity unbound(World w, String type, double x, double y, double z) {
        if (type == null) return null;
        try {
            Class<? extends Entity> cls = net.minecraft.entity.EntityList.getClass(new net.minecraft.util.ResourceLocation(type));
            // a Lua mod's mob has no class of its own: the vanilla type it starts from (Peers.view does the same)
            String base = cls == null ? Registrar.luaMobBase(type) : null;
            if (base != null) cls = net.minecraft.entity.EntityList.getClass(new net.minecraft.util.ResourceLocation(base));
            if (cls == null) return null;
            Entity e = Peers.construct(cls, w);
            e.setPosition(x, y, z);
            return e;
        } catch (Throwable t) {
            return null;
        }
    }
}
