/* net.minecraft.entity.Entity, bridged. Every entity is the engine's - it has an engine entity, which the world
 * holds, saves, tracks to the clients and collides - and a Java Entity is its object on the mod's side. There are
 * two kinds of those:
 *
 *   a VIEW   of an engine entity the engine simulates itself (a player, a vanilla zombie, an item): slopcraft.forge.
 *            Peers binds it (sc_bind), refreshes its fields from the engine before a mod's code runs (sc_pull) and
 *            sends back what the code changed (sc_push);
 *   a SIM    the object of an entity of a Forge mod's own class (slopcraft.forge.Sim): the Java object IS the
 *            simulation, as it is in Forge - its onUpdate is the entity's tick, run with vanilla's own bodies of the
 *            vanilla classes it extends - and the engine entity is its body in the world. What the engine owns of it
 *            (health, fire, air, the hurt timers, potions, equipment, collision with the world) stays the engine's:
 *            move() is the engine's collision, attackEntityFrom the engine's damage, onEntityUpdate the engine's
 *            base tick. What the Java changes (position, motion, rotations, size, flags) goes back after every call
 *            (sc_push); what the engine changed since (a knockback, a teleport) wins on the next sc_pull.
 *
 * The fields are vanilla's, by name and type, because mods and vanilla's own code read them directly. The members
 * written here are the wiring; every other member of vanilla's Entity runs vanilla's own body, put there by
 * java/tools/Transplant.java in place of the stub java/tools/ShimGen.java generates. A private method named
 * sc_vanilla_X is given vanilla's body of X, so the wiring can fall back to it (for a sim, say). */
package net.minecraft.entity;

import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.network.datasync.DataParameter;
import net.minecraft.network.datasync.DataSerializers;
import net.minecraft.network.datasync.EntityDataManager;
import net.minecraft.util.DamageSource;
import net.minecraft.util.math.AxisAlignedBB;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.World;

import java.util.Random;

public abstract class Entity implements net.minecraft.command.ICommandSender,
        net.minecraftforge.common.capabilities.ICapabilitySerializable<NBTTagCompound> {
    /* vanilla's static state, in vanilla's order: the data parameters' ids follow from it */
    private static final org.apache.logging.log4j.Logger LOGGER = org.apache.logging.log4j.LogManager.getLogger();
    private static final java.util.List<net.minecraft.item.ItemStack> EMPTY_EQUIPMENT = java.util.Collections.emptyList();
    private static final AxisAlignedBB ZERO_AABB = new AxisAlignedBB(0.0D, 0.0D, 0.0D, 0.0D, 0.0D, 0.0D);
    private static double renderDistanceWeight = 1.0D;
    /** the ids of Java objects no engine entity stands behind (a template, a multi-part entity's parts before they
     *  are placed): far above the engine's, so none is ever equal to an engine entity */
    private static int nextEntityID = 0x40000000;
    protected static final DataParameter<Byte> FLAGS = EntityDataManager.createKey(Entity.class, DataSerializers.BYTE);
    private static final DataParameter<Integer> AIR = EntityDataManager.createKey(Entity.class, DataSerializers.VARINT);
    private static final DataParameter<String> CUSTOM_NAME = EntityDataManager.createKey(Entity.class, DataSerializers.STRING);
    private static final DataParameter<Boolean> CUSTOM_NAME_VISIBLE = EntityDataManager.createKey(Entity.class, DataSerializers.BOOLEAN);
    private static final DataParameter<Boolean> SILENT = EntityDataManager.createKey(Entity.class, DataSerializers.BOOLEAN);
    private static final DataParameter<Boolean> NO_GRAVITY = EntityDataManager.createKey(Entity.class, DataSerializers.BOOLEAN);

    private int entityId;
    public boolean preventEntitySpawning;
    private final java.util.List<Entity> riddenByEntities = new java.util.ArrayList<>();
    protected int rideCooldown;
    private Entity ridingEntity;
    public boolean forceSpawn;
    public World world;
    public double prevPosX, prevPosY, prevPosZ;
    public double posX, posY, posZ;
    public double motionX, motionY, motionZ;
    public float rotationYaw, rotationPitch, prevRotationYaw, prevRotationPitch;
    private AxisAlignedBB boundingBox = ZERO_AABB;
    public boolean onGround, collidedHorizontally, collidedVertically, collided, velocityChanged;
    protected boolean isInWeb;
    public boolean isDead;
    public float width = 0.6F, height = 1.8F;
    public float prevDistanceWalkedModified, distanceWalkedModified, distanceWalkedOnStepModified;
    public float fallDistance;
    public double lastTickPosX, lastTickPosY, lastTickPosZ;
    public float stepHeight;
    public boolean noClip;
    public float entityCollisionReduction;
    protected Random rand;
    public int ticksExisted;
    private int fire;
    protected boolean inWater;
    public int hurtResistantTime;
    protected boolean firstUpdate = true;
    protected boolean isImmuneToFire;
    protected EntityDataManager dataManager;
    public boolean isAirBorne;
    /** the engine entity's portal cooldown (pulled and pushed like the position) */
    public int timeUntilPortal;
    protected boolean inPortal;
    protected int portalCounter;
    public int dimension;
    protected java.util.UUID entityUniqueID;
    protected String cachedUniqueIdString;
    private final net.minecraft.command.CommandResultStats cmdResultStats = new net.minecraft.command.CommandResultStats();
    protected boolean glowing;
    private final java.util.Set<String> tags = new java.util.HashSet<>();
    private final double[] pistonDeltas = new double[] {0.0D, 0.0D, 0.0D};
    public boolean updateBlocked;
    /** Forge's getEntityData: the mod's own compound for the entity (saved with the mod's own fields) */
    private NBTTagCompound customEntityData;
    public boolean captureDrops = false;
    public java.util.ArrayList<net.minecraft.entity.item.EntityItem> capturedDrops = new java.util.ArrayList<>();
    /** Forge's capabilities of the entity (AttachCapabilitiesEvent), gathered the first time they are asked for */
    private net.minecraftforge.common.capabilities.CapabilityDispatcher capabilities;
    private boolean isAddedToWorld;

    /* ---- SlopCraft: the engine entity this is the object of */
    public boolean sc_bound;
    public int sc_id;
    /** a Forge mod's entity, simulated by this object (see above); false for a view */
    public boolean sc_sim;
    /** a part of a multi-part entity (slopcraft.forge.Parts): its parent's code places it, its box goes with the
     *  parent's; nothing else is kept in step */
    public boolean sc_part;
    public boolean sc_sneaking, sc_sprinting;
    public float sc_health, sc_yawHead;
    public int sc_fire, sc_heldSlot, sc_air = 300;
    public boolean sc_inLava, sc_invisible;

    public Entity(World worldIn) {
        this.entityId = nextEntityID++;
        this.world = worldIn;
        this.rand = new Random();
        this.entityUniqueID = net.minecraft.util.math.MathHelper.getRandomUUID(this.rand);
        this.cachedUniqueIdString = this.entityUniqueID.toString();
        this.setPosition(0.0D, 0.0D, 0.0D);
        if (worldIn != null && worldIn.provider != null) this.dimension = worldIn.provider.getDimension();
        this.dataManager = new EntityDataManager(this);
        this.dataManager.register(FLAGS, (byte) 0);
        this.dataManager.register(AIR, 300);
        this.dataManager.register(CUSTOM_NAME_VISIBLE, false);
        this.dataManager.register(CUSTOM_NAME, "");
        this.dataManager.register(SILENT, false);
        this.dataManager.register(NO_GRAVITY, false);
        this.entityInit();
        // Forge: the constructing event (the capabilities are gathered the first time they are asked for)
        try { net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(new net.minecraftforge.event.entity.EntityEvent.EntityConstructing(this)); }
        catch (Throwable t) { slopcraft.forge.Host.log(1, "forge: EntityConstructing for " + getClass().getName() + ": " + t); }
    }

    protected abstract void entityInit();
    protected abstract void readEntityFromNBT(NBTTagCompound compound);
    protected abstract void writeEntityToNBT(NBTTagCompound compound);

    public int getEntityId() { return entityId; }
    public void setEntityId(int id) { this.entityId = id; }

    /** the engine entity's UUID (a player's is its profile's). Asked before the view is bound to its engine entity
     *  (a constructor that makes the player's profile), it is a stand-in until the engine's can be had: a stand-in
     *  kept for good made the client's player and the server's two different players to a mod comparing them
     *  (IndustrialCraft's request for a tile entity's fields) */
    private boolean sc_uuidKnown;
    public java.util.UUID getUniqueID() {
        if (!sc_uuidKnown && sc_bound) {
            java.util.UUID u = slopcraft.forge.Engine.entityUuid(this);
            if (u != null) { entityUniqueID = u; cachedUniqueIdString = u.toString(); sc_uuidKnown = true; }
        }
        return entityUniqueID;
    }

    public java.util.UUID getPersistentID() { return getUniqueID(); }
    public String getCachedUniqueIdString() { getUniqueID(); return cachedUniqueIdString; }
    public void setUniqueId(java.util.UUID uniqueIdIn) {
        this.entityUniqueID = uniqueIdIn;
        this.cachedUniqueIdString = uniqueIdIn.toString();
        this.sc_uuidKnown = !sc_bound;
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.setUuid(this, uniqueIdIn);
    }
    public EntityDataManager getDataManager() { return dataManager; }
    public World getEntityWorld() { return world; }

    /** vanilla's: an entity is its id (an engine entity's is the engine's) */
    @Override public boolean equals(Object o) { return o instanceof Entity && ((Entity) o).entityId == this.entityId; }
    @Override public int hashCode() { return entityId; }

    /* ---- the box: vanilla keeps it beside the position, and so does the Java object */
    public void setPosition(double x, double y, double z) {
        this.posX = x; this.posY = y; this.posZ = z;
        float f = this.width / 2.0F;
        this.boundingBox = new AxisAlignedBB(x - (double) f, y, z - (double) f, x + (double) f, y + (double) this.height, z + (double) f);
    }

    protected void setSize(float width, float height) {
        if (width == this.width && height == this.height) return;
        this.width = width;
        this.height = height;
        double w = width / 2.0D;
        this.boundingBox = new AxisAlignedBB(posX - w, posY, posZ - w, posX + w, posY + height, posZ + w);
    }

    public AxisAlignedBB getEntityBoundingBox() { return boundingBox; }
    public void setEntityBoundingBox(AxisAlignedBB bb) { this.boundingBox = bb; }

    public boolean isSneaking() { return sc_sim || !sc_bound ? getFlag(1) : sc_sneaking; }
    public boolean isSprinting() { return sc_sim || !sc_bound ? getFlag(3) : sc_sprinting; }
    public boolean isBurning() { return sc_fire > 0; }
    public boolean isInWater() { return inWater; }
    public boolean isInLava() { return sc_inLava; }
    public boolean isInvisible() { return sc_sim || !sc_bound ? getFlag(5) : sc_invisible; }

    public void setDead() {
        this.isDead = true;
        if (sc_bound && world != null) slopcraft.forge.Bridge.entityKill(this);
    }

    /** a view's damage is the engine's; a sim of the mod's own kind (not living) has vanilla's Entity.attackEntityFrom */
    public boolean attackEntityFrom(DamageSource source, float amount) {
        if (sc_sim || !sc_bound) return sc_vanilla_attackEntityFrom(source, amount);
        if (world == null || source == null) return false;
        return slopcraft.forge.Bridge.damage(this, source, amount);
    }
    private boolean sc_vanilla_attackEntityFrom(DamageSource source, float amount) { return false; }

    public Entity changeDimension(int dimensionIn) {
        return changeDimension(dimensionIn, null);
    }

    /** Forge's changeDimension(dim, teleporter): vanilla's Teleporter (or none) finds or builds a portal as the
     *  engine does; a mod's own ITeleporter places the entity itself, in the new world, once it is there. The
     *  player's view moves with it (the engine keeps its id), so the mod's reference stays good. */
    public Entity changeDimension(int dimensionIn, net.minecraftforge.common.util.ITeleporter teleporter) {
        if (!sc_bound || world == null || world.isRemote) return null;
        // ForgeHooks.onTravelToDimension: the engine's changeDimension posts it (MOD_EV_TRAVEL_DIMENSION), for every
        // traveller, and refuses the journey when a handler cancels it
        boolean portal = teleporter == null || teleporter.getClass() == net.minecraft.world.Teleporter.class;
        sc_push();
        if (!slopcraft.forge.Bridge.changeDimension(this, dimensionIn, portal)) return null;
        if (!portal) {
            sc_pull();
            teleporter.placeEntity(world, this, rotationYaw);
            slopcraft.forge.Bridge.teleport(this, posX, posY, posZ, rotationYaw, rotationPitch);
        }
        return this;
    }

    /** a teleport: a view's engine entity moves now (a sim's goes with the rest of its fields) */
    public void setLocationAndAngles(double x, double y, double z, float yaw, float pitch) {
        this.prevPosX = x; this.prevPosY = y; this.prevPosZ = z;
        this.lastTickPosX = x; this.lastTickPosY = y; this.lastTickPosZ = z;
        this.rotationYaw = yaw; this.rotationPitch = pitch;
        this.setPosition(x, y, z);
        if (sc_bound && world != null && !world.isRemote && !sc_sim) slopcraft.forge.Bridge.teleport(this, x, y, z, yaw, pitch);
    }

    public void moveToBlockPosAndAngles(BlockPos pos, float yaw, float pitch) {
        setLocationAndAngles(pos.getX() + 0.5D, pos.getY(), pos.getZ() + 0.5D, yaw, pitch);
    }

    public void setPositionAndUpdate(double x, double y, double z) { setLocationAndAngles(x, y, z, rotationYaw, rotationPitch); }

    public void setPositionAndRotation(double x, double y, double z, float yaw, float pitch) {
        this.prevPosX = this.posX = x; this.prevPosY = this.posY = y; this.prevPosZ = this.posZ = z;
        this.prevRotationYaw = this.rotationYaw = yaw; this.prevRotationPitch = this.rotationPitch = pitch;
        this.setPosition(x, y, z);
        this.setRotation(yaw, pitch);
        if (sc_bound && world != null && !world.isRemote && !sc_sim) slopcraft.forge.Bridge.teleport(this, x, y, z, yaw, pitch);
    }

    public NBTTagCompound getEntityData() {
        if (customEntityData == null) customEntityData = new NBTTagCompound();
        return customEntityData;
    }

    private boolean sc_capsGathered;
    private net.minecraftforge.common.capabilities.CapabilityDispatcher sc_caps() {
        if (!sc_capsGathered) {
            sc_capsGathered = true;
            try { capabilities = net.minecraftforge.event.ForgeEventFactory.gatherCapabilities(this); }
            catch (Throwable t) { slopcraft.forge.Host.log(1, "forge: the capabilities of " + getClass().getName() + ": " + t); }
        }
        return capabilities;
    }
    public boolean hasCapability(net.minecraftforge.common.capabilities.Capability<?> capability, net.minecraft.util.EnumFacing facing) {
        net.minecraftforge.common.capabilities.CapabilityDispatcher d = sc_caps();
        return d != null && d.hasCapability(capability, facing);
    }
    public <T> T getCapability(net.minecraftforge.common.capabilities.Capability<T> capability, net.minecraft.util.EnumFacing facing) {
        net.minecraftforge.common.capabilities.CapabilityDispatcher d = sc_caps();
        return d == null ? null : d.getCapability(capability, facing);
    }

    /* ---- what the engine does to an entity: fire and air are the engine's */
    public void setFire(int seconds) { slopcraft.forge.Engine.fire(this, Math.max(1, seconds)); if (sc_fire < seconds * 20) sc_fire = seconds * 20; }
    public void extinguish() { slopcraft.forge.Engine.fire(this, 0); sc_fire = 0; }
    public int getAir() { return sc_bound ? sc_air : this.dataManager.get(AIR); }
    public void setAir(int air) {
        this.dataManager.set(AIR, air);
        sc_air = air;
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "air", true, air);
    }

    /** Entity.updateFallState, as vanilla has it (a mod's override calls it with super) */
    protected void updateFallState(double y, boolean onGroundIn, net.minecraft.block.state.IBlockState state, BlockPos pos) {
        if (onGroundIn) {
            if (this.fallDistance > 0.0F && state != null) state.getBlock().onFallenUpon(this.world, pos, this, this.fallDistance);
            this.fallDistance = 0.0F;
        } else if (y < 0.0D) {
            this.fallDistance = (float) ((double) this.fallDistance - y);
        }
    }

    public void addVelocity(double x, double y, double z) {
        this.motionX += x; this.motionY += y; this.motionZ += z;
        this.isAirBorne = true;
        if (!sc_sim) sc_push();
    }

    public String getName() {
        if (hasCustomName()) return getCustomNameTag();
        String n = sc_bound ? slopcraft.forge.Engine.entityName(this) : null;
        if (n != null) return n;
        String s = net.minecraft.entity.EntityList.getEntityString(this);
        return net.minecraft.util.text.translation.I18n.translateToLocal("entity." + (s == null ? "generic" : s) + ".name");
    }
    /** vanilla's: nothing, for a subclass to add to (a boss adds the player to its boss bar; slopcraft.forge.Bridge) */
    public void addTrackingPlayer(net.minecraft.entity.player.EntityPlayerMP player) {}
    public void removeTrackingPlayer(net.minecraft.entity.player.EntityPlayerMP player) {}

    /* the custom name: a sim's is its own (and the engine's copy follows); a view's is the engine entity's */
    public boolean hasCustomName() {
        if (sc_bound && !sc_sim) { String n = slopcraft.forge.Sim.string(this, "custom_name"); return n != null && !n.isEmpty(); }
        return !this.dataManager.get(CUSTOM_NAME).isEmpty();
    }
    public String getCustomNameTag() {
        if (sc_bound && !sc_sim) { String n = slopcraft.forge.Sim.string(this, "custom_name"); return n == null ? "" : n; }
        return this.dataManager.get(CUSTOM_NAME);
    }
    public void setCustomNameTag(String name) {
        this.dataManager.set(CUSTOM_NAME, name == null ? "" : name);
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.setString(this, "custom_name", name == null ? "" : name);
    }
    public void setAlwaysRenderNameTag(boolean alwaysRenderNameTag) {
        this.dataManager.set(CUSTOM_NAME_VISIBLE, alwaysRenderNameTag);
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "custom_name_visible", true, alwaysRenderNameTag ? 1 : 0);
    }
    public void setSilent(boolean isSilent) {
        this.dataManager.set(SILENT, isSilent);
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "silent", true, isSilent ? 1 : 0);
    }
    public void setNoGravity(boolean noGravity) {
        this.dataManager.set(NO_GRAVITY, noGravity);
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "no_gravity", true, noGravity ? 1 : 0);
    }
    public void setInvisible(boolean invisible) {
        this.setFlag(5, invisible);
        sc_invisible = invisible;
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "invisible", true, invisible ? 1 : 0);
    }
    public void setGlowing(boolean glowingIn) {
        this.glowing = glowingIn;
        if (world != null && !this.world.isRemote) this.setFlag(6, this.glowing);
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "glowing", true, glowingIn ? 1 : 0);
    }
    public void setEntityInvulnerable(boolean isInvulnerable) {
        sc_vanilla_setEntityInvulnerable(isInvulnerable);
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "invulnerable", true, isInvulnerable ? 1 : 0);
    }
    private void sc_vanilla_setEntityInvulnerable(boolean isInvulnerable) {}

    @Override public String toString() {
        return String.format("%s['%s'/%d, l='%s', x=%.2f, y=%.2f, z=%.2f]", getClass().getSimpleName(), getName(), entityId,
                             world == null ? "~NULL~" : "dim" + world.sc_dim, posX, posY, posZ);
    }

    /** Entity.entityDropItem with Forge's capture of a dying mob's drops (LivingDropsEvent) */
    public net.minecraft.entity.item.EntityItem entityDropItem(net.minecraft.item.ItemStack stack, float offsetY) {
        if (stack == null || stack.isEmpty() || world == null) return null;
        net.minecraft.entity.item.EntityItem e = new net.minecraft.entity.item.EntityItem(world, posX, posY + (double) offsetY, posZ, stack);
        e.setDefaultPickupDelay();
        if (captureDrops) this.capturedDrops.add(e);
        else world.spawnEntity(e);
        return e;
    }

    /** vanilla's: the team of the entity's UUID on its world's scoreboard (the engine's) */
    public net.minecraft.scoreboard.Team getTeam() { return world == null ? null : world.getScoreboard().getPlayersTeam(getCachedUniqueIdString()); }
    /** vanilla's: isOnScoreboardTeam(entityIn.getTeam()), over the engine's teams (World.getScoreboard) */
    public boolean isOnSameTeam(Entity entityIn) {
        net.minecraft.scoreboard.Team t = getTeam();
        return t != null && entityIn != null && t.isSameTeam(entityIn.getTeam());
    }

    /* ---- riding: the engine's (entity_start_riding) */
    public boolean startRiding(Entity entityIn) { return startRiding(entityIn, false); }
    public boolean startRiding(Entity entityIn, boolean force) {
        if (!sc_bound || world == null || entityIn == null || !entityIn.sc_bound) return false;
        sc_push();
        entityIn.sc_push();
        boolean r = slopcraft.forge.Bridge.ride(this, entityIn, force);
        if (r) { sc_pull(); entityIn.sc_pull(); }
        return r;
    }
    public void dismountRidingEntity() { if (sc_bound && world != null) { sc_push(); slopcraft.forge.Bridge.ride(this, null, false); sc_pull(); } }
    public void removePassengers() { for (Entity p : getPassengers()) p.dismountRidingEntity(); }

    /* what riding last gave, and the engine's riding count then: the same answer while no entity anywhere has mounted,
     * dismounted or gone (vanilla reads its own fields; this was a crossing each time, several a tick for every mob) */
    private int[] sc_ridingSeen;
    private int sc_ridingEpoch = slopcraft.forge.Bridge.NO_EPOCH;
    private int[] sc_riding() {
        if (!sc_bound || world == null) return null;
        int epoch = slopcraft.forge.Bridge.ridingEpoch();
        int[] r = sc_ridingSeen;
        if (r != null && epoch != slopcraft.forge.Bridge.NO_EPOCH && epoch == sc_ridingEpoch) return r;
        r = slopcraft.forge.Bridge.riding(this);
        sc_ridingSeen = r;
        sc_ridingEpoch = epoch;
        return r;
    }
    public Entity getRidingEntity() {
        int[] r = sc_riding();
        return r == null || r.length == 0 || r[0] < 0 ? null : slopcraft.forge.Peers.view(world, r[0]);
    }
    public boolean isRiding() { int[] r = sc_riding(); return r != null && r.length > 0 && r[0] >= 0; }
    public java.util.List<Entity> getPassengers() {
        int[] r = sc_riding();
        java.util.List<Entity> out = new java.util.ArrayList<>();
        for (int i = 1; r != null && i < r.length; i++) { Entity e = slopcraft.forge.Peers.view(world, r[i]); if (e != null) out.add(e); }
        return out;
    }
    public boolean isBeingRidden() { int[] r = sc_riding(); return r != null && r.length > 1; }
    public boolean isPassenger(Entity entityIn) { for (Entity p : getPassengers()) if (p.equals(entityIn)) return true; return false; }
    public Entity getLowestRidingEntity() {
        Entity e = this;
        for (int i = 0; i < 8 && e.isRiding(); i++) { Entity v = e.getRidingEntity(); if (v == null) break; e = v; }
        return e;
    }
    public Entity getControllingPassenger() { java.util.List<Entity> l = getPassengers(); return l.isEmpty() ? null : l.get(0); }

    public net.minecraft.server.MinecraftServer getServer() { return world == null ? null : world.getMinecraftServer(); }

    public void playSound(net.minecraft.util.SoundEvent soundIn, float volume, float pitch) {
        if (world != null && !isSilent()) world.playSound(null, posX, posY, posZ, soundIn, getSoundCategory(), volume, pitch);
    }

    /* ---- the tick: what the engine's tick of an entity runs, when the entity is a sim (slopcraft.forge.Sim) */
    public void onUpdate() {
        if (!sc_sim) return;                    // a view: the engine ticks its entity
        if (!this.world.isRemote) this.setFlag(6, this.isGlowing());
        this.onEntityUpdate();
    }

    /** Entity.onEntityUpdate - the fire, the water, the portals, the last positions - is the engine's base tick */
    public void onEntityUpdate() {
        if (sc_sim && sc_bound && !world.isRemote) slopcraft.forge.Sim.baseUpdate(this);
        this.firstUpdate = false;
    }

    /** Entity.move: the engine's collision (and what vanilla's does on the way: the fall, the blocks walked into,
     *  the steps' sounds) */
    public void move(net.minecraft.entity.MoverType type, double x, double y, double z) {
        if (!sc_bound || world == null) {
            this.setPosition(posX + x, posY + y, posZ + z);
            return;
        }
        sc_push();
        double[] r = slopcraft.forge.Bridge.move(this, type == null ? 0 : type.ordinal(), x, y, z);
        if (r == null) return;
        setPosition(r[0], r[1], r[2]);
        motionX = r[3]; motionY = r[4]; motionZ = r[5];
        onGround = r[6] != 0; collidedHorizontally = r[7] != 0; collidedVertically = r[8] != 0;
        collided = collidedHorizontally || collidedVertically;
        if (r.length > 11) { fallDistance = (float) r[9]; isInWeb = r[10] != 0; distanceWalkedModified = (float) r[11]; }
        sc_synced();
    }

    public void setPositionAndRotationDirect(double x, double y, double z, float yaw, float pitch, int posRotationIncrements, boolean teleport) {
        setPosition(x, y, z);
        setRotation(yaw, pitch);
    }
    /** an entity with no equipment of its own (the living ones and the players have theirs) */
    public void setItemStackToSlot(net.minecraft.inventory.EntityEquipmentSlot slotIn, net.minecraft.item.ItemStack stack) {}

    /** Entity.getBrightnessForRender: the packed light at the entity's eyes (sky << 20 | block << 4), the world's
     *  getCombinedLight there - 0 where the column is not loaded */
    public int getBrightnessForRender() {
        if (world == null) return 0xF000F0;
        net.minecraft.util.math.BlockPos.MutableBlockPos pos = new net.minecraft.util.math.BlockPos.MutableBlockPos(
            net.minecraft.util.math.MathHelper.floor(posX), 0, net.minecraft.util.math.MathHelper.floor(posZ));
        if (!world.isBlockLoaded(pos)) return 0;
        pos.setY(net.minecraft.util.math.MathHelper.floor(posY + (double) getEyeHeight()));
        return world.getCombinedLight(pos, 0);
    }

    /** Entity.getBrightness: the light where the entity is, 0..1 */
    public float getBrightness() {
        if (world == null) return 1.0F;
        int x = net.minecraft.util.math.MathHelper.floor(posX), z = net.minecraft.util.math.MathHelper.floor(posZ);
        int y = net.minecraft.util.math.MathHelper.floor(posY + getEyeHeight());
        int l = slopcraft.forge.Engine.light(world, x, y, z, 6);
        float f = l / 15.0F;
        return f / (4.0F - 3.0F * f);   // WorldProvider's brightness table
    }
    /** EntityDataManager.set's call back; the layer sends what changed after the tick (slopcraft.forge.Entities) */
    public void notifyDataManagerChange(DataParameter<?> key) {}
    public boolean handleWaterMovement() { return inWater; }

    /** a status a server sent (World.setEntityState): the engine's client already did vanilla's part of it, so a
     *  mod's handleStatusUpdate calling super gets nothing more here */
    public void handleStatusUpdate(byte id) {}

    /** vanilla's Entity.writeToNBT. An engine entity on the server writes the engine's compound of it (Forge's
     *  ForgeData and ForgeCaps with it, and a Forge entity's own writeEntityToNBT, which the engine's save asks it
     *  for): what a mod that carries a mob about (Carry On) or copies one keeps is the whole of it. An object not in
     *  the world (one a mod made and set up) and a client's view write vanilla's fields of the Java object. */
    public NBTTagCompound writeToNBT(NBTTagCompound compound) {
        if (sc_bound && world != null && !world.isRemote) {
            NBTTagCompound c = slopcraft.forge.Engine.entityNbt(this);
            if (c != null) {
                if (!sc_sim) {
                    if (customEntityData != null && !customEntityData.isEmpty()) c.setTag("ForgeData", customEntityData);
                    if (capabilities != null) {
                        try { c.setTag("ForgeCaps", capabilities.serializeNBT()); } catch (Throwable t) { /* not written */ }
                    }
                }
                compound.merge(c);
                return compound;
            }
        }
        return sc_vanilla_writeToNBT(compound);
    }
    private NBTTagCompound sc_vanilla_writeToNBT(NBTTagCompound compound) { return compound; }

    /** vanilla's Entity.readFromNBT. An engine entity on the server reads it into the engine's entity (as
     *  /entitydata does), and the Java object its own fields (writeEntityToNBT's, ForgeData, ForgeCaps); then the
     *  view is pulled again */
    public void readFromNBT(NBTTagCompound compound) {
        if (sc_bound && world != null && !world.isRemote && compound != null && slopcraft.forge.Engine.entityNbtSet(this, compound)) {
            try { sc_readOwn(compound); }
            catch (Throwable t) { slopcraft.forge.Host.log(1, "forge: " + getClass().getName() + ".readEntityFromNBT failed: " + t); }
            sc_pull();
            return;
        }
        sc_vanilla_readFromNBT(compound);
    }
    private void sc_vanilla_readFromNBT(NBTTagCompound compound) {}

    /** the mod's own fields and Forge's ForgeData, into / out of the engine's compound (slopcraft.forge.Entities) */
    public final void sc_writeOwn(NBTTagCompound c) {
        writeEntityToNBT(c);
        if (customEntityData != null && !customEntityData.isEmpty()) c.setTag("ForgeData", customEntityData);
        if (capabilities != null) {
            try { c.setTag("ForgeCaps", capabilities.serializeNBT()); } catch (Throwable t) { /* not saved */ }
        }
    }

    public final void sc_readOwn(NBTTagCompound c) {
        if (c.hasKey("ForgeData")) customEntityData = c.getCompoundTag("ForgeData");
        if (c.hasKey("ForgeCaps") && sc_caps() != null) {
            try { capabilities.deserializeNBT(c.getCompoundTag("ForgeCaps")); } catch (Throwable t) { /* its defaults */ }
        }
        if (sc_sim) {
            if (c.hasKey("CustomName", 8)) this.dataManager.set(CUSTOM_NAME, c.getString("CustomName"));
            if (c.hasKey("CustomNameVisible")) this.dataManager.set(CUSTOM_NAME_VISIBLE, c.getBoolean("CustomNameVisible"));
            if (c.hasKey("Silent")) this.dataManager.set(SILENT, c.getBoolean("Silent"));
            if (c.hasKey("NoGravity")) this.dataManager.set(NO_GRAVITY, c.getBoolean("NoGravity"));
            if (c.hasKey("Glowing")) this.glowing = c.getBoolean("Glowing");
            if (c.hasKey("Invulnerable")) sc_vanilla_setEntityInvulnerable(c.getBoolean("Invulnerable"));
            if (c.hasKey("Tags", 9)) {
                net.minecraft.nbt.NBTTagList l = c.getTagList("Tags", 8);
                for (int i = 0; i < l.tagCount(); i++) this.tags.add(l.getStringTagAt(i));
            }
        }
        readEntityFromNBT(c);
    }

    /* ---- the binding: slopcraft.forge.Peers drives these */
    public final void sc_bind(World w, int id) {
        this.world = w;
        this.sc_id = id;
        this.sc_ridingSeen = null;
        this.entityId = id;
        this.sc_bound = true;
        this.sc_uuidKnown = false;
        this.isAddedToWorld = true;
    }

    /* The fields a push sends and a pull merges (see the header). sc_last holds, per field, the value both sides
     * last agreed on: a pull takes the engine's value only where the engine's differs from it (the engine changed
     * it), so what the Java changed since is kept, and a push sends what differs from it. */
    private static final int S_X = 0, S_Y = 1, S_Z = 2, S_MX = 3, S_MY = 4, S_MZ = 5, S_YAW = 6, S_PITCH = 7, S_W = 8, S_H = 9,
                             S_NOCLIP = 10, S_PORTAL = 11, S_FALL = 12, S_GROUND = 13, SL = 14;
    private final double[] sc_last = new double[SL];
    private boolean sc_lastValid;

    /** after move(): the engine and the Java object agree on the position and the motion */
    private void sc_synced() {
        sc_last[S_X] = posX; sc_last[S_Y] = posY; sc_last[S_Z] = posZ; sc_last[S_MX] = motionX; sc_last[S_MY] = motionY; sc_last[S_MZ] = motionZ;
        sc_last[S_FALL] = fallDistance; sc_last[S_GROUND] = onGround ? 1 : 0;
    }

    private double sc_merge(int i, double engine, double mine) {
        double r = !sc_lastValid || engine != sc_last[i] ? engine : mine;
        sc_last[i] = engine;
        return r;
    }

    /* the array a pull is read into, kept with the view; a pull inside a pull of the same view (a mod's
     * setPosition asking for its own view again) gets an array of its own */
    private double[] sc_pullBuf;
    private boolean sc_pulling;
    /** what the last pull read (EntityPlayer.sc_refreshPlayer takes the abilities from it) */
    protected double[] sc_lastPull;
    /** the same for slopcraft.forge.Sim.push */
    public double[] sc_pushBuf;
    public boolean sc_pushing;

    /** Refresh the fields from the engine; false if the engine entity is gone. */
    public final boolean sc_pull() {
        if (sc_part) return !isDead;
        if (!sc_bound || world == null) return false;
        if (sc_pulling) return sc_pull(new double[slopcraft.forge.Bridge.ENTITY_FIELDS]);
        if (sc_pullBuf == null) sc_pullBuf = new double[slopcraft.forge.Bridge.ENTITY_FIELDS];
        sc_pulling = true;
        try { return sc_pull(sc_pullBuf); }
        finally { sc_pulling = false; }
    }

    private boolean sc_pull(double[] buf) {
        double[] v = slopcraft.forge.Bridge.entityState(this, buf);
        sc_lastPull = v;
        if (v == null || v.length < 23 || v[22] == 0) return false;
        double x = sc_merge(S_X, v[0], posX), y = sc_merge(S_Y, v[1], posY), z = sc_merge(S_Z, v[2], posZ);
        float w = (float) sc_merge(S_W, v[16], width), h = (float) sc_merge(S_H, v[17], height);
        if (x != posX || y != posY || z != posZ || w != width || h != height || boundingBox == ZERO_AABB) {
            width = w; height = h;
            setPosition(x, y, z);
        }
        motionX = sc_merge(S_MX, v[3], motionX); motionY = sc_merge(S_MY, v[4], motionY); motionZ = sc_merge(S_MZ, v[5], motionZ);
        rotationYaw = (float) sc_merge(S_YAW, v[6], rotationYaw); rotationPitch = (float) sc_merge(S_PITCH, v[7], rotationPitch);
        sc_yawHead = (float) v[8];
        onGround = sc_merge(S_GROUND, v[9], onGround ? 1 : 0) != 0;
        ticksExisted = (int) v[10]; dimension = (int) v[11];
        sc_health = (float) v[12]; sc_sneaking = v[13] != 0; sc_sprinting = v[14] != 0;
        if (v[15] != 0) isDead = true;
        fallDistance = (float) sc_merge(S_FALL, v[18], fallDistance);
        sc_fire = (int) v[19];
        fire = sc_fire;
        inWater = v[20] != 0; sc_heldSlot = (int) v[21];
        if (v.length >= 26) { lastTickPosX = v[23]; lastTickPosY = v[24]; lastTickPosZ = v[25]; }
        if (v.length >= 29) timeUntilPortal = (int) sc_merge(S_PORTAL, v[28], timeUntilPortal);
        if (v.length >= 50) {
            sc_air = (int) v[42]; sc_inLava = v[43] != 0; hurtResistantTime = (int) v[44]; sc_invisible = v[45] != 0;
            prevPosX = v[46]; prevPosY = v[47]; prevPosZ = v[48];
            noClip = sc_merge(S_NOCLIP, v[49], noClip ? 1 : 0) != 0;
        }
        sc_lastValid = true;
        sc_pulled(v);
        return true;
    }

    /** what a subclass reads of the engine's state besides Entity's own (EntityLivingBase: the rider's input) */
    protected void sc_pulled(double[] v) {}

    /** Send back what the mod's code changed. A view sends its position, motion, rotation and size; a sim all of
     *  what it simulates (slopcraft.forge.Sim.push). */
    public final void sc_push() {
        if (!sc_bound || world == null || sc_part) return;
        if (sc_sim) {
            slopcraft.forge.Sim.push(this);
        } else {
            if (isDead) return;
            if (!sc_lastValid || posX != sc_last[S_X] || posY != sc_last[S_Y] || posZ != sc_last[S_Z] || motionX != sc_last[S_MX]
                || motionY != sc_last[S_MY] || motionZ != sc_last[S_MZ])
                slopcraft.forge.Bridge.entityMove(this);
            if (!sc_lastValid || rotationYaw != sc_last[S_YAW] || rotationPitch != sc_last[S_PITCH] || width != sc_last[S_W]
                || height != sc_last[S_H] || (noClip ? 1 : 0) != sc_last[S_NOCLIP])
                slopcraft.forge.Bridge.pose(this);
            if (sc_lastValid && timeUntilPortal != sc_last[S_PORTAL]) slopcraft.forge.Bridge.portalCooldown(this);
        }
        sc_last[S_X] = posX; sc_last[S_Y] = posY; sc_last[S_Z] = posZ;
        sc_last[S_MX] = motionX; sc_last[S_MY] = motionY; sc_last[S_MZ] = motionZ;
        sc_last[S_YAW] = rotationYaw; sc_last[S_PITCH] = rotationPitch; sc_last[S_W] = width; sc_last[S_H] = height;
        sc_last[S_NOCLIP] = noClip ? 1 : 0; sc_last[S_PORTAL] = timeUntilPortal;
        sc_last[S_FALL] = fallDistance; sc_last[S_GROUND] = onGround ? 1 : 0;
        sc_lastValid = true;
        sc_pushed();
    }

    /** [fgmisc] what a subclass sends back of its own fields after a push (EntityItem: its lifespan) */
    protected void sc_pushed() {}

    /** a client's copy: nothing goes back, so the next pull takes all of the engine's */
    public final void sc_forget() { sc_lastValid = false; }

    /** a new sim whose onInitialSpawn is still to run (before its first tick, as vanilla runs it) */
    public boolean sc_pendingSpawn;

    /* ---- the engine's virtual calls into a sim (slopcraft.forge.Sim.virt): vanilla's protected methods are called
     * from here, inside the class. NaN: not this class's to answer (the engine's own default). */
    public double sc_virt(int op, int i0, int i1, int i2, double d0, double d1, double d2, String s) {
        switch (op) {
            case slopcraft.forge.Sim.V_ATTACK: return attackEntityFrom(slopcraft.forge.Sim.source(world, s, i0, i1, i2), (float) d0) ? 1 : 0;
            case slopcraft.forge.Sim.V_CAN_COLLIDE: return canBeCollidedWith() ? 1 : 0;
            case slopcraft.forge.Sim.V_CAN_PUSH: return canBePushed() ? 1 : 0;
            case slopcraft.forge.Sim.V_EYE_HEIGHT: return getEyeHeight();
            case slopcraft.forge.Sim.V_INVULNERABLE: return isEntityInvulnerable(slopcraft.forge.Sim.source(world, s, i0, i1, i2)) ? 1 : 0;
            case slopcraft.forge.Sim.V_FALL: fall((float) d0, (float) d1); return 0;
            case slopcraft.forge.Sim.V_INTERACT: {
                Entity p = slopcraft.forge.Peers.view(world, i0);
                if (!(p instanceof net.minecraft.entity.player.EntityPlayer)) return 0;
                boolean r = processInitialInteract((net.minecraft.entity.player.EntityPlayer) p,
                                                   i1 == 1 ? net.minecraft.util.EnumHand.OFF_HAND : net.minecraft.util.EnumHand.MAIN_HAND);
                ((net.minecraft.entity.player.EntityPlayer) p).inventory.sc_flush();
                p.sc_push();
                return r ? 1 : 0;
            }
            case slopcraft.forge.Sim.V_COLLIDE_PLAYER: {
                Entity p = slopcraft.forge.Peers.view(world, i0);
                if (p instanceof net.minecraft.entity.player.EntityPlayer) { onCollideWithPlayer((net.minecraft.entity.player.EntityPlayer) p); p.sc_push(); }
                return 0;
            }
            case slopcraft.forge.Sim.V_MOUNTED_Y: return getMountedYOffset();
            case slopcraft.forge.Sim.V_Y_OFFSET: return getYOffset();
            case slopcraft.forge.Sim.V_UPDATE_PASSENGER: {
                Entity p = slopcraft.forge.Peers.view(world, i0);
                if (p == null) return 0;
                updatePassenger(p);
                p.sc_push();
                return 1;
            }
            case slopcraft.forge.Sim.V_FIT_PASSENGER: {
                Entity p = slopcraft.forge.Peers.view(world, i0);
                return p != null && canFitPassenger(p) ? 1 : 0;
            }
            case slopcraft.forge.Sim.V_LIGHTNING: {
                Entity b = slopcraft.forge.Peers.view(world, i0);
                onStruckByLightning(b instanceof net.minecraft.entity.effect.EntityLightningBolt ? (net.minecraft.entity.effect.EntityLightningBolt) b
                                                                                                  : new net.minecraft.entity.effect.EntityLightningBolt(world, posX, posY, posZ, true));
                return 0;
            }
            case slopcraft.forge.Sim.V_KILLED: {
                Entity v = slopcraft.forge.Peers.view(world, i0);
                if (v instanceof EntityLivingBase) onKillEntity((EntityLivingBase) v);
                return 0;
            }
            case slopcraft.forge.Sim.V_HIT_BY: return hitByEntity(slopcraft.forge.Peers.view(world, i0)) ? 1 : 0;
            case slopcraft.forge.Sim.V_STEP:
                playStepSound(new BlockPos(i0, i1, i2), net.minecraft.block.Block.getStateById((int) d0).getBlock());
                return 0;
            case slopcraft.forge.Sim.V_STATUS: handleStatusUpdate((byte) i0); return 0;
            case slopcraft.forge.Sim.V_PART_ATTACK:
                return slopcraft.forge.Parts.attack(this, (int) d1, slopcraft.forge.Sim.source(world, s, i0, i1, i2), (float) d0) ? 1 : 0;
            case slopcraft.forge.Sim.V_TRACK: {
                Entity p = slopcraft.forge.Peers.view(world, i0);
                if (p instanceof net.minecraft.entity.player.EntityPlayerMP) {
                    if (i1 != 0) addTrackingPlayer((net.minecraft.entity.player.EntityPlayerMP) p);
                    else removeTrackingPlayer((net.minecraft.entity.player.EntityPlayerMP) p);
                }
                return 0;
            }
            case slopcraft.forge.Sim.V_SOLID: return getCollisionBoundingBox() != null ? 1 : 0;
            default: return Double.NaN;
        }
    }

    /** the same for the calls that answer a name (a sound, a loot table); null: the engine's own */
    public String sc_virtS(int op, int i0, int i1, int i2, String s) { return null; }

    /* ---- what slopcraft.forge.Sim reads of vanilla's protected and private state */
    public final boolean sc_flag(int flag) { return getFlag(flag); }
    public final boolean sc_immuneToFire() { return isImmuneToFire; }
    public final boolean sc_isInWeb() { return isInWeb; }
    public final void sc_setInPortal(boolean p) { this.inPortal = p; }
    public final boolean sc_firstUpdate() { return firstUpdate; }
}
