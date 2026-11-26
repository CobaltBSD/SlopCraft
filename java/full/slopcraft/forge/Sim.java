/* Sim - the entities a Forge mod's own classes simulate.
 *
 * In Forge an entity is its Java object: its onUpdate is its tick, its AI tasks, path finder and move helper steer
 * it, its attackEntityFrom and onDeath decide what a hit does, and the vanilla classes it extends (EntityMob,
 * EntitySpider, EntityThrowable...) run their own code under it. So here too: an entity of a class a Forge mod
 * registered is a SIM (Entity.sc_sim). The engine keeps it in the world as it keeps every entity - it saves it, tracks
 * it to the clients, collides it, damages it, and owns its health, fire, air, potions and equipment - but its tick is
 * the Java object's onUpdate, and the engine's calls that vanilla makes virtual (attackEntityFrom, onDeath,
 * onDeathUpdate, knockBack, the sounds, canDespawn, getCanSpawnHere, processInitialInteract, updatePassenger...) are
 * the Java object's methods: src/forge/forge_sim.inc puts trampolines in the type's EntityVT that come here, and a
 * mod's override calling super comes back to the engine's own (Entity, EntityLivingBase, EntityLiving).
 *
 * The object and its engine entity are kept in step around every call: sc_pull before (what the engine changed
 * since the last call wins), push after (what the Java changed: position, motion, rotations, size, flags, the body
 * and head yaw, the limb swing, the name...). The engine never simulates a sim's movement itself; the Java's
 * move() is the engine's collision.
 *
 * Which classes: every entity class a Forge mod registers, except those extending a vanilla class whose Java the
 * layer keeps as a view of the engine's own simulation (a boat, an item, an experience orb, a lightning bolt, a
 * villager, a player): IndustrialCraft's boats stay engine boats with the mod's overrides on top. */
package slopcraft.forge;

import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLiving;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.world.World;

public final class Sim {
    private Sim() {}

    /* ---- which classes */
    private static final Class<?>[] VIEW_ONLY = {
        net.minecraft.entity.item.EntityBoat.class, net.minecraft.entity.item.EntityItem.class,
        net.minecraft.entity.item.EntityXPOrb.class, net.minecraft.entity.effect.EntityLightningBolt.class,
        net.minecraft.entity.passive.EntityVillager.class, net.minecraft.entity.player.EntityPlayer.class,
    };
    private static final java.util.Map<Class<?>, Boolean> SIM_CLASS = new java.util.concurrent.ConcurrentHashMap<>();

    public static boolean isSimClass(Class<?> cls) {
        if (cls == null) return false;
        return SIM_CLASS.computeIfAbsent(cls, c -> {
            if (c.getName().startsWith("net.minecraft.")) return false;
            for (Class<?> v : VIEW_ONLY) if (v.isAssignableFrom(c)) return false;
            return true;
        });
    }

    /* flags for SimNative.entitySim (src/forge/forge_sim.inc): what the class is, which the engine's type says too */
    static final int F_SIM = 1, F_LIVING = 2, F_MONSTER = 4, F_ANIMAL = 8, F_FLYING = 16, F_BOSS = 32, F_WATER = 64, F_FIRE = 128,
                     F_MULTIPART = 256, F_AGEABLE = 512;

    /** Registrar: an entity type the engine now knows, whose class a Forge mod simulates */
    static void register(String mod, String name, Class<? extends Entity> cls, Entity template) {
        if (!isSimClass(cls)) return;
        int f = F_SIM;
        if (EntityLivingBase.class.isAssignableFrom(cls)) f |= F_LIVING;
        if (net.minecraft.entity.monster.IMob.class.isAssignableFrom(cls)) f |= F_MONSTER;
        if (net.minecraft.entity.passive.EntityAnimal.class.isAssignableFrom(cls)) f |= F_ANIMAL;
        if (net.minecraft.entity.EntityAgeable.class.isAssignableFrom(cls)) f |= F_AGEABLE;
        if (net.minecraft.entity.EntityFlying.class.isAssignableFrom(cls)) f |= F_FLYING;
        if (net.minecraft.entity.passive.EntityWaterMob.class.isAssignableFrom(cls)) f |= F_WATER;
        if (net.minecraft.entity.IEntityMultiPart.class.isAssignableFrom(cls)) f |= F_MULTIPART;
        try { if (template != null && !template.isNonBoss()) f |= F_BOSS; } catch (Throwable t) { /* not one */ }
        try { if (template != null && template.isImmuneToFire()) f |= F_FIRE; } catch (Throwable t) { /* not */ }
        try {
            Entity[] parts = template == null ? null : template.getParts();
            if (parts != null && parts.length > 0) f |= F_MULTIPART | (Math.min(parts.length, 64) << 16);
        } catch (Throwable t) { /* none */ }
        SimNative.entitySim(mod, name, f);
    }

    /* ---- the object and its engine entity in step */

    /** after a sim ran: what its Java changed goes to its engine entity (on the server; a client's copy of a sim is
     *  the engine's, interpolated from what the server sends, so only what the client asks of it goes back there:
     *  its eye height, whether a crosshair picks it, whether it is pushed) */
    public static void push(Entity e) {
        if (!e.sc_bound || e.world == null) return;
        // the array is the entity's own, kept for the next push (SimNative.push copies it out before anything that could
        // come back here); a push of the same entity from inside this one - a mod's getEyeHeight pushing it - gets its own.
        // The slots a kind of entity does not write stay as they were made, zero, as in a new array.
        if (e.sc_pushing) { push(e, new double[42]); return; }
        if (e.sc_pushBuf == null) e.sc_pushBuf = new double[42];
        e.sc_pushing = true;
        try { push(e, e.sc_pushBuf); }
        finally { e.sc_pushing = false; }
    }

    private static void push(Entity e, double[] v) {
        v[0] = e.posX; v[1] = e.posY; v[2] = e.posZ;
        v[3] = e.motionX; v[4] = e.motionY; v[5] = e.motionZ;
        v[6] = e.rotationYaw; v[7] = e.rotationPitch;
        v[10] = e.onGround ? 1 : 0; v[11] = e.fallDistance; v[12] = e.width; v[13] = e.height;
        v[14] = e.stepHeight; v[15] = e.noClip ? 1 : 0;
        int flags = 0;
        for (int i = 0; i < 8; i++) if (i != 0 && e.sc_flag(i)) flags |= 1 << i;
        v[16] = flags;
        v[17] = e.sc_immuneToFire() ? 1 : 0;
        v[26] = e.timeUntilPortal; v[27] = e.isAirBorne ? 1 : 0;
        v[28] = e.collidedHorizontally ? 1 : 0; v[29] = e.collidedVertically ? 1 : 0;
        v[30] = e.isSilent() ? 1 : 0; v[31] = e.hasNoGravity() ? 1 : 0; v[32] = e.getAlwaysRenderNameTag() ? 1 : 0;
        v[33] = e.getIsInvulnerable() ? 1 : 0; v[34] = e.entityCollisionReduction; v[35] = e.isDead ? 1 : 0;
        if (e instanceof EntityLivingBase) {
            EntityLivingBase l = (EntityLivingBase) e;
            v[8] = l.rotationYawHead; v[9] = l.renderYawOffset;
            v[18] = l.limbSwing; v[19] = l.limbSwingAmount; v[20] = l.prevLimbSwingAmount;
            v[21] = l.swingProgress; v[22] = l.prevSwingProgress;
            v[23] = l.moveForward; v[24] = l.moveStrafing; v[25] = l.deathTime;
            v[36] = l.sc_isJumping() ? 1 : 0;
            if (!e.world.isRemote) l.sc_flushEquipment();
        } else {
            v[8] = e.rotationYaw;
        }
        v[37] = e.isBurning() ? 1 : 0;
        v[38] = e.getEyeHeight();
        v[39] = e.canBeCollidedWith() ? 1 : 0;
        v[40] = e.canBePushed() ? 1 : 0;
        v[41] = e instanceof EntityLiving && ((EntityLiving) e).isAIDisabled() ? 1 : 0;
        SimNative.push(e.world.sc_dim, e.world.isRemote, e.sc_id, v, e.world.isRemote ? null : e.hasCustomName() ? e.getCustomNameTag() : "");
        if (!e.world.isRemote) Parts.push(e);
    }

    /** the engine's base tick of a sim (Entity.onEntityUpdate and EntityLivingBase.onEntityUpdate are the engine's) */
    public static void baseUpdate(Entity e) {
        e.sc_push();
        SimNative.baseUpdate(e.world.sc_dim, e.sc_id, e instanceof EntityLivingBase);
        e.sc_pull();
    }

    /** PlayerInteractionManager.tryHarvestBlock: the engine's player breaks the block as if it had dug it */
    public static boolean harvest(Entity p, net.minecraft.util.math.BlockPos pos) {
        try { return SimNative.harvest(p.world.sc_dim, p.sc_id, pos.getX(), pos.getY(), pos.getZ()); }
        catch (Throwable t) { fail("harvest", t); return false; }
    }

    /** EntityPlayer.setSpawnPoint: the engine's player respawns there (null clears it) */
    public static void spawnPoint(Entity p, net.minecraft.util.math.BlockPos pos, boolean forced) {
        try {
            SimNative.spawnPoint(p.world.sc_dim, p.sc_id, pos == null ? 0 : pos.getX(), pos == null ? 0 : pos.getY(), pos == null ? 0 : pos.getZ(),
                                 forced, pos == null, 0);
        } catch (Throwable t) { fail("spawnPoint", t); }
    }

    /** the engine's part of a sim's death; false when LivingDeathEvent was cancelled */
    public static boolean death(EntityLivingBase e, net.minecraft.util.DamageSource cause) {
        if (!e.sc_bound || e.world == null || e.world.isRemote) return true;
        e.sc_push();
        String type = cause == null ? "generic" : cause.getDamageType();
        int[] ids = Bridge.sourceIds(cause);
        boolean r = SimNative.death(e.world.sc_dim, e.sc_id, type, ids[0], ids[1], ids[2]);
        e.sc_pull();
        return r;
    }

    public static Entity related(Entity e, int which) {
        int id = SimNative.related(e.world.sc_dim, e.world.isRemote, e.sc_id, which);
        return id < 0 ? null : Peers.view(e.world, id);
    }
    public static void setRelated(Entity e, int which, Entity other) {
        SimNative.setRelated(e.world.sc_dim, e.sc_id, which, other != null && other.sc_bound ? other.sc_id : -1);
    }
    public static double prop(Entity e, String key, boolean set, double value) {
        if (!e.sc_bound || e.world == null) return 0;
        return SimNative.prop(e.world.sc_dim, e.world.isRemote, e.sc_id, key, set, value);
    }
    public static String string(Entity e, String key) {
        return e.sc_bound && e.world != null ? SimNative.string(e.world.sc_dim, e.world.isRemote, e.sc_id, key) : null;
    }
    public static void setString(Entity e, String key, String value) {
        if (e.sc_bound && e.world != null && !e.world.isRemote) SimNative.setString(e.world.sc_dim, e.sc_id, key, value);
    }
    public static void setUuid(Entity e, java.util.UUID u) {
        if (e.sc_bound && e.world != null && !e.world.isRemote && u != null)
            SimNative.setUuid(e.world.sc_dim, e.sc_id, u.getMostSignificantBits(), u.getLeastSignificantBits());
    }

    /** /gamerule changed a rule: CommandGameRule.notifyGameRuleChange, where Forge posts GameRuleChangeEvent with the
     *  overworld's rules (Twilight Forest tells its clients whether progression is enforced) */
    static void gameRuleChanged(int dim, String name) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(0, false);
            if (w != null) net.minecraftforge.event.ForgeEventFactory.onGameRuleChange(w.getGameRules(), name, Peers.server());
        } catch (Throwable t) { fail("GameRuleChangeEvent of " + name, t); }
        finally { Host.setLogicalServer(saved); }
    }

    /** the server's player let go of the use key: the item it was using stops (a bow looses its arrow) */
    static void release(int playerId, int dim) {
        World w = Peers.world(dim, false);
        net.minecraft.entity.player.EntityPlayer p = Peers.player(w, playerId);
        if (p == null || !p.isHandActive()) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        Peers.enter();
        if (TRACE) Host.log(0, "sim release " + p.getActiveItemStack() + " count " + p.getItemInUseCount());
        try { p.stopActiveHand(); }
        catch (Throwable t) { fail("onPlayerStoppedUsing of " + p.getActiveItemStack(), t); }
        finally {
            p.inventory.sc_flush();
            p.sc_push();
            Peers.exit();
            Host.setLogicalServer(saved);
        }
    }

    /** a server player's use of a Forge item, each tick (EntityLivingBase.updateActiveHand: onUsingTick, and
     *  onItemUseFinish when the time is up) */
    static void tickUse(net.minecraft.entity.player.EntityPlayer p) {
        if (p == null || !p.isHandActive()) return;
        Peers.enter();
        try { p.sc_tickActiveHand(); }
        catch (Throwable t) { fail("using " + p.getActiveItemStack(), t); p.resetActiveHand(); }
        finally {
            p.inventory.sc_flush();
            p.sc_push();
            Peers.exit();
        }
    }

    /** the client's player started using a Forge item (its onItemRightClick's setActiveHand): the engine's client
     *  animates it and sends the release */
    public static void clientUse(Entity p, int hand) {
        if (p.sc_bound && p.world != null && p.world.isRemote) SimNative.clientUse(p.sc_id, p.world.sc_dim, hand);
    }

    /** the engine world's info a mod reads or sets by name (the weather's times) */
    public static long worldInfo(int dim, boolean remote, String key, boolean set, long value) {
        return SimNative.worldInfo(dim, remote, key, set, value);
    }

    /** World.setEntityState: the engine sends SPacketEntityStatus to the players tracking the entity */
    public static void status(Entity e, byte state) {
        if (e.sc_bound && e.world != null && !e.world.isRemote) {
            e.sc_push();
            SimNative.status(e.world.sc_dim, e.sc_id, state);
        }
    }

    /** EntityTracker.sendToTracking: a vanilla packet a mod's code made, in the play protocol's own bytes, to the
     *  players tracking the entity (and the entity itself, when it is a player and andSelf) */
    public static void sendPacket(Entity e, net.minecraft.network.Packet<?> p, boolean andSelf) {
        if (e == null || p == null || !e.sc_bound || e.world == null || e.world.isRemote) return;
        try {
            Integer id = net.minecraft.network.EnumConnectionState.PLAY.getPacketId(net.minecraft.network.EnumPacketDirection.CLIENTBOUND, p);
            if (id == null) { Host.log(1, "forge: " + p.getClass().getName() + " is no packet a client is sent"); return; }
            net.minecraft.network.PacketBuffer b = new net.minecraft.network.PacketBuffer(io.netty.buffer.Unpooled.buffer());
            p.writePacketData(b);
            e.sc_push();
            SimNative.sendPacket(e.world.sc_dim, e.sc_id, id, Net.bytes(b), andSelf);
        } catch (Throwable t) {
            Host.log(1, "forge: sending " + p.getClass().getName() + ": " + t);
        }
    }

    /** EntityTracker.getTrackingPlayers: the server's players the engine sends the entity to */
    public static java.util.Set<net.minecraft.entity.player.EntityPlayer> trackingPlayers(Entity e) {
        java.util.Set<net.minecraft.entity.player.EntityPlayer> out = new java.util.HashSet<>();
        if (e == null || !e.sc_bound || e.world == null || e.world.isRemote) return out;
        int[] ids = SimNative.trackingPlayers(e.world.sc_dim, e.sc_id);
        for (int i = 0; ids != null && i < ids.length; i++) {
            net.minecraft.entity.player.EntityPlayer p = Peers.player(e.world, ids[i]);
            if (p != null) out.add(p);
        }
        return out;
    }

    /* A sim's code that throws: logged (once for each place and kind of failure, with its trace), and the entity
     * carries on - as one mob's bug should not take its whole mod down with it. (Forge itself would stop the game.) */
    private static final java.util.Set<String> FAILED = java.util.concurrent.ConcurrentHashMap.newKeySet();
    static void fail(String what, Throwable t) {
        Throwable c = t;
        while (c.getCause() != null && c.getCause() != c) c = c.getCause();
        StackTraceElement[] st = c.getStackTrace();
        String key = what + "|" + c.getClass().getName() + "|" + (st.length > 0 ? st[0].toString() : "");
        if (FAILED.size() < 2000 && FAILED.add(key)) {
            Host.log(1, "forge: " + what + ": " + c);
            Host.logThrowable(c);
        }
    }

    /* ---- the engine's calls into a sim: forge_sim.inc's trampolines */

    private static Entity sim(int handle, int id, int dim, boolean remote) {
        World w = Peers.world(dim, remote);
        return Peers.entity(w, id, handle);
    }

    /** the entity's tick: its onUpdate, as World.updateEntity runs it */
    static void tick(int handle, int id, int dim, boolean remote, boolean pendingSpawn) {
        Entity e = sim(handle, id, dim, remote);
        if (e == null) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        Peers.enter();
        try {
            if (pendingSpawn) e.sc_pendingSpawn = true;
            if (!remote && e.sc_pendingSpawn) initialSpawn(e);
            if (e.updateBlocked && !remote) return;
            e.onUpdate();
            if (e instanceof EntityLivingBase) ((EntityLivingBase) e).sc_tickModPotions();
            if (TRACE && !remote && e.ticksExisted % 20 == 0) trace(e);
        } catch (Throwable t) {
            fail("ticking " + e.getClass().getName(), t);
        } finally {
            if (!remote) {
                e.sc_push();
                Entities.sync(e);
            } else {
                push(e);
                Parts.client(e);
                e.sc_forget();
            }
            Peers.exit();
            Host.setLogicalServer(saved);
        }
    }

    /* -Dslopcraft.forge.simTrace=true (slopcraft-forge.txt jvmArgs): a line a second about each sim */
    static final boolean TRACE = Boolean.getBoolean("slopcraft.forge.simTrace");
    private static void trace(Entity e) {
        StringBuilder b = new StringBuilder("sim ").append(e.getClass().getSimpleName()).append('#').append(e.sc_id)
            .append(String.format(" pos %.1f %.1f %.1f mot %.2f %.2f %.2f yaw %.0f", e.posX, e.posY, e.posZ, e.motionX, e.motionY, e.motionZ, e.rotationYaw));
        if (e instanceof EntityLivingBase) b.append(String.format(" hp %.1f", ((EntityLivingBase) e).getHealth()));
        if (e instanceof EntityLiving) {
            EntityLiving l = (EntityLiving) e;
            EntityLivingBase t = l.getAttackTarget();
            b.append(" target ").append(t == null ? "-" : t.getClass().getSimpleName() + "#" + t.sc_id);
            b.append(" path ").append(l.getNavigator() != null && !l.getNavigator().noPath() ? "yes" : "no");
            StringBuilder tasks = new StringBuilder();
            for (net.minecraft.entity.ai.EntityAITasks.EntityAITaskEntry te : l.tasks.taskEntries) if (te.using)
                tasks.append(te.action.getClass().getSimpleName()).append(',');
            b.append(" tasks ").append(tasks);
            if (e instanceof net.minecraft.entity.EntityCreature) {
                net.minecraft.entity.EntityCreature c = (net.minecraft.entity.EntityCreature) e;
                b.append(" home ").append(c.getHomePosition()).append(" r ").append(c.getMaximumHomeDistance());
            }
            for (net.minecraft.entity.player.EntityPlayer p : e.world.playerEntities)
                b.append(String.format(" | player#%d %.1f %.1f %.1f dmg-off %s alive %s ab %s", p.sc_id, p.posX, p.posY, p.posZ,
                                       p.capabilities.disableDamage, p.isEntityAlive(), java.util.Arrays.toString(Engine.abilities(p))));
        }
        Host.log(0, b.toString());
    }

    /** onInitialSpawn, which vanilla runs before a new mob's first tick (summoned, spawned, placed by a structure) */
    private static void initialSpawn(Entity e) {
        e.sc_pendingSpawn = false;
        if (!(e instanceof EntityLiving)) return;
        EntityLiving l = (EntityLiving) e;
        try {
            net.minecraft.util.math.BlockPos p = new net.minecraft.util.math.BlockPos(l);
            l.onInitialSpawn(l.world.getDifficultyForLocation(p), null);
        } catch (Throwable t) {
            fail("onInitialSpawn of " + e.getClass().getName(), t);
        }
    }

    /* the virtual calls: an op, the entity, up to three ints (entity ids, a potion, a hand), three doubles and a string
     * (a damage type). The ops are forge_sim.inc's SV_*. */
    public static final int V_CAN_DESPAWN = 1, V_CAN_COLLIDE = 2, V_CAN_PUSH = 3, V_EYE_HEIGHT = 4, V_POTION_OK = 5, V_ATTRIBUTE = 6,
                     V_BREATHE = 7, V_IS_CHILD = 8, V_VOLUME = 9, V_PITCH = 10, V_XP = 11, V_SPAWN_HERE = 12, V_NOT_COLLIDING = 13,
                     V_MAX_IN_CHUNK = 14, V_INITIAL_SPAWN = 15, V_INVULNERABLE = 16, V_KNOCKBACK = 17, V_FALL = 18, V_DEATH = 19,
                     V_DEATH_UPDATE = 20, V_INTERACT = 21, V_COLLIDE_PLAYER = 22, V_MOUNTED_Y = 23, V_Y_OFFSET = 24,
                     V_UPDATE_PASSENGER = 25, V_FIT_PASSENGER = 26, V_LIGHTNING = 27, V_KILLED = 28, V_HIT_BY = 29, V_STEP = 30,
                     V_TALK = 31, V_CAN_ATTACK = 32, V_PART_ATTACK = 33, V_STATUS = 34, V_SOLID = 35, V_LEASH = 36, V_ATTACK = 37, V_TRACK = 38;

    static double virt(int op, int handle, int id, int dim, boolean remote, int i0, int i1, int i2, double d0, double d1, double d2, String s) {
        Entity e = sim(handle, id, dim, remote);
        if (e == null) return Double.NaN;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        Peers.enter();
        try {
            if (op == V_INITIAL_SPAWN) { e.sc_pendingSpawn = true; return 1; }
            return e.sc_virt(op, i0, i1, i2, d0, d1, d2, s);
        } catch (Throwable t) {
            fail("calling " + e.getClass().getName() + " (" + op + ")", t);
            return Double.NaN;
        } finally {
            if (!remote) e.sc_push(); else e.sc_forget();
            Peers.exit();
            Host.setLogicalServer(saved);
        }
    }

    public static final int VS_HURT = 1, VS_DEATH = 2, VS_AMBIENT = 3, VS_LOOT = 4;

    static String virtS(int op, int handle, int id, int dim, boolean remote, int i0, int i1, int i2, String s) {
        Entity e = sim(handle, id, dim, remote);
        if (e == null) return null;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            return e.sc_virtS(op, i0, i1, i2, s);
        } catch (Throwable t) {
            fail("asking " + e.getClass().getName() + " (" + op + ")", t);
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** a DamageSource for the engine's damage: type, immediate and true source ids, the engine's flags */
    public static net.minecraft.util.DamageSource source(World w, String type, int immediate, int source, int flags) {
        return Damage.of(type == null ? "generic" : type, immediate >= 0 ? Peers.view(w, immediate) : null,
                         source >= 0 ? Peers.view(w, source) : null, flags);
    }
}
