/* net.minecraft.entity.EntityLivingBase, bridged (see Entity for the two kinds of Java entity: views and sims).
 *
 * What the engine owns of a living thing - its health, its potions, its equipment, the hurt and death timers, the
 * damage it takes (attackEntityFrom is the engine's, armour, knockback and death included) - is read from and
 * written to the engine, for a view and a sim alike. What a sim simulates - its movement (travel, jump), its body
 * and head rotation, its arm swing, the item it uses, its drops - runs vanilla's own code here: this class's tick
 * is vanilla's with the engine's parts left to the engine (the equipment packets, the base tick), and every member
 * not written here has vanilla's body (java/tools/Transplant.java).
 *
 * ATTRIBUTES are real: the attribute map is vanilla's own class, and the vanilla classes between this one and a mod's
 * run for real too, so every class registers what vanilla's does. The engine's own base type supplies each
 * attribute's starting value; slopcraft.forge.Bridge.entityCreated reads back only what the mod's
 * applyEntityAttributes actually changed. Once bound, the instances of the engine's attributes are the engine's
 * (slopcraft.forge.EngineAttributes): what a mod reads and changes there is what moves and hurts the entity. */
package net.minecraft.entity;

import net.minecraft.entity.ai.attributes.AbstractAttributeMap;
import net.minecraft.entity.ai.attributes.AttributeMap;
import net.minecraft.entity.ai.attributes.IAttribute;
import net.minecraft.entity.ai.attributes.IAttributeInstance;
import net.minecraft.inventory.EntityEquipmentSlot;
import net.minecraft.item.ItemStack;
import net.minecraft.network.datasync.DataParameter;
import net.minecraft.network.datasync.DataSerializers;
import net.minecraft.network.datasync.EntityDataManager;
import net.minecraft.util.DamageSource;
import net.minecraft.util.EnumHand;
import net.minecraft.world.World;

public abstract class EntityLivingBase extends Entity {
    /* vanilla's static state, in vanilla's order */
    private static final org.apache.logging.log4j.Logger LOGGER = org.apache.logging.log4j.LogManager.getLogger();
    private static final java.util.UUID SPRINTING_SPEED_BOOST_ID = java.util.UUID.fromString("662A6B8D-DA3E-4C1C-8813-96EA6097278D");
    private static final net.minecraft.entity.ai.attributes.AttributeModifier SPRINTING_SPEED_BOOST =
        new net.minecraft.entity.ai.attributes.AttributeModifier(SPRINTING_SPEED_BOOST_ID, "Sprinting speed boost", 0.30000001192092896D, 2).setSaved(false);
    public static final IAttribute SWIM_SPEED =
        new net.minecraft.entity.ai.attributes.RangedAttribute(null, "forge.swimSpeed", 1.0D, 0.0D, 1024.0D).setShouldWatch(true);
    protected static final DataParameter<Byte> HAND_STATES = EntityDataManager.createKey(EntityLivingBase.class, DataSerializers.BYTE);
    private static final DataParameter<Float> HEALTH = EntityDataManager.createKey(EntityLivingBase.class, DataSerializers.FLOAT);
    private static final DataParameter<Integer> POTION_EFFECTS = EntityDataManager.createKey(EntityLivingBase.class, DataSerializers.VARINT);
    private static final DataParameter<Boolean> HIDE_PARTICLES = EntityDataManager.createKey(EntityLivingBase.class, DataSerializers.BOOLEAN);
    private static final DataParameter<Integer> ARROW_COUNT_IN_ENTITY = EntityDataManager.createKey(EntityLivingBase.class, DataSerializers.VARINT);

    private AbstractAttributeMap attributeMap;
    private final net.minecraft.util.CombatTracker combatTracker = new net.minecraft.util.CombatTracker(this);
    private final java.util.Map<net.minecraft.potion.Potion, net.minecraft.potion.PotionEffect> activePotionsMap = new java.util.HashMap<>();
    private final net.minecraft.util.NonNullList<ItemStack> handInventory = net.minecraft.util.NonNullList.withSize(2, ItemStack.EMPTY);
    private final net.minecraft.util.NonNullList<ItemStack> armorArray = net.minecraft.util.NonNullList.withSize(4, ItemStack.EMPTY);
    public boolean isSwingInProgress;
    public EnumHand swingingHand;
    public int swingProgressInt;
    public int arrowHitTimer;
    public int hurtTime, maxHurtTime;
    public float attackedAtYaw;
    public int deathTime;
    public float prevSwingProgress, swingProgress;
    protected int ticksSinceLastSwing;
    public float prevLimbSwingAmount, limbSwingAmount, limbSwing;
    public int maxHurtResistantTime = 20;
    public float prevCameraPitch, cameraPitch;
    public float randomUnused2, randomUnused1;
    /* what a renderer animates a living thing by (RenderLivingBase); a view's are the engine's, pulled with the rest */
    public float renderYawOffset, prevRenderYawOffset, rotationYawHead, prevRotationYawHead;
    public float jumpMovementFactor = 0.02F;
    protected net.minecraft.entity.player.EntityPlayer attackingPlayer;
    protected int recentlyHit;
    protected boolean dead;
    protected int idleTime;
    protected float prevOnGroundSpeedFactor, onGroundSpeedFactor, movedDistance, prevMovedDistance, unused180;
    protected int scoreValue;
    protected float lastDamage;
    protected boolean isJumping;
    /** the living thing's input: a sim's own, a view's the engine's (a player's, from CPacketInput, which a vehicle
     *  it rides steers by) */
    public float moveStrafing, moveVertical, moveForward, randomYawVelocity;
    protected int newPosRotationIncrements;
    protected double interpTargetX, interpTargetY, interpTargetZ, interpTargetYaw, interpTargetPitch;
    private boolean potionsNeedUpdate = true;
    private EntityLivingBase lastAttackedEntity;
    private int lastAttackedEntityTime;
    private float landMovementFactor;
    private int jumpTicks;
    private float absorptionAmount;
    protected ItemStack activeItemStack = ItemStack.EMPTY;
    protected int activeItemStackUseCount;
    protected int ticksElytraFlying;
    private final net.minecraftforge.items.IItemHandlerModifiable handHandler = new net.minecraftforge.items.wrapper.EntityHandsInvWrapper(this);
    private final net.minecraftforge.items.IItemHandlerModifiable armorHandler = new net.minecraftforge.items.wrapper.EntityArmorInvWrapper(this);
    private final net.minecraftforge.items.IItemHandler joinedHandler = new net.minecraftforge.items.wrapper.CombinedInvWrapper(armorHandler, handHandler);

    private float sc_localHealth;

    public EntityLivingBase(World worldIn) {
        super(worldIn);
        this.applyEntityAttributes();
        this.sc_localHealth = this.getMaxHealth();
        this.preventEntitySpawning = true;
        this.randomUnused1 = (float) ((Math.random() + 1.0D) * 0.009999999776482582D);
        this.setPosition(this.posX, this.posY, this.posZ);
        this.randomUnused2 = (float) Math.random() * 12398.0F;
        this.rotationYaw = (float) (Math.random() * (Math.PI * 2D));
        this.rotationYawHead = this.rotationYaw;
        this.stepHeight = 0.6F;
    }

    protected void entityInit() {
        this.dataManager.register(HAND_STATES, (byte) 0);
        this.dataManager.register(POTION_EFFECTS, 0);
        this.dataManager.register(HIDE_PARTICLES, false);
        this.dataManager.register(ARROW_COUNT_IN_ENTITY, 0);
        this.dataManager.register(HEALTH, 1.0F);
    }

    protected void applyEntityAttributes() {
        AbstractAttributeMap m = this.getAttributeMap();
        m.registerAttribute(SharedMonsterAttributes.MAX_HEALTH);
        m.registerAttribute(SharedMonsterAttributes.KNOCKBACK_RESISTANCE);
        m.registerAttribute(SharedMonsterAttributes.MOVEMENT_SPEED);
        m.registerAttribute(SharedMonsterAttributes.ARMOR);
        m.registerAttribute(SharedMonsterAttributes.ARMOR_TOUGHNESS);
        m.registerAttribute(SWIM_SPEED);
    }

    /** vanilla's AttributeMap, whose instances of the engine's attributes are the engine's once this is bound
     *  (slopcraft.forge.EngineAttributes): what a mod reads and changes there is what moves and hurts the entity */
    public AbstractAttributeMap getAttributeMap() {
        if (this.attributeMap == null) this.attributeMap = new slopcraft.forge.EngineAttributes.Map(this);
        return this.attributeMap;
    }

    public IAttributeInstance getEntityAttribute(IAttribute attribute) {
        return this.getAttributeMap().getAttributeInstance(attribute);
    }

    /* ---- health: the engine's */
    public final float getMaxHealth() { return (float) this.getEntityAttribute(SharedMonsterAttributes.MAX_HEALTH).getAttributeValue(); }
    public float getHealth() { return sc_bound ? sc_health : sc_localHealth; }
    public void setHealth(float health) {
        if (sc_bound) {
            slopcraft.forge.Bridge.setHealth(this, health);
            sc_health = Math.max(0.0F, Math.min(health, getMaxHealth()));
        } else {
            sc_localHealth = Math.max(0.0F, Math.min(health, getMaxHealth()));
        }
    }

    /** the engine's damage (Forge's events, the invulnerable ticks, armour and potions, the knockback, the death - the
     *  engine calls onDeath of a sim when it dies of it); a mod's override calling super comes here */
    public boolean attackEntityFrom(DamageSource source, float amount) {
        if (!sc_bound || world == null || source == null) return false;
        if (world.isRemote) return false;
        return slopcraft.forge.Bridge.damage(this, source, amount);
    }

    /* ---- the engine's record of who fought whom */
    public EntityLivingBase getRevengeTarget() {
        if (!sc_bound || world == null) return null;
        net.minecraft.entity.Entity e = slopcraft.forge.Sim.related(this, 0);
        return e instanceof EntityLivingBase ? (EntityLivingBase) e : null;
    }
    public int getRevengeTimer() { return sc_bound && world != null ? (int) slopcraft.forge.Sim.prop(this, "revenge_timer", false, 0) : 0; }
    public void setRevengeTarget(EntityLivingBase livingBase) {
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.setRelated(this, 0, livingBase);
    }
    public EntityLivingBase getAttackingEntity() {
        if (!sc_bound || world == null) return null;
        net.minecraft.entity.Entity e = slopcraft.forge.Sim.related(this, 1);
        if (e instanceof EntityLivingBase) return (EntityLivingBase) e;
        return getRevengeTarget();
    }

    /* ---- the tick of a sim: vanilla's EntityLivingBase.onUpdate, but for what the engine does for every living thing
     * (the equipment's packets and attribute changes, the stuck arrows, the combat tracker) */
    public void onUpdate() {
        if (!sc_sim) return;
        if (net.minecraftforge.common.ForgeHooks.onLivingUpdate(this)) return;
        super.onUpdate();
        this.sc_vanilla_updateActiveHand();
        if (!this.world.isRemote && !this.glowing) {
            boolean flag = this.isPotionActive(net.minecraft.init.MobEffects.GLOWING);
            if (this.getFlag(6) != flag) this.setFlag(6, flag);
        }
        this.onLivingUpdate();
        double d0 = this.posX - this.prevPosX;
        double d1 = this.posZ - this.prevPosZ;
        float f3 = (float) (d0 * d0 + d1 * d1);
        float f4 = this.renderYawOffset;
        float f5 = 0.0F;
        this.prevOnGroundSpeedFactor = this.onGroundSpeedFactor;
        float f = 0.0F;
        if (f3 > 0.0025000002F) {
            f = 1.0F;
            f5 = (float) Math.sqrt((double) f3) * 3.0F;
            float f1 = (float) net.minecraft.util.math.MathHelper.atan2(d1, d0) * (180F / (float) Math.PI) - 90.0F;
            float f2 = net.minecraft.util.math.MathHelper.abs(net.minecraft.util.math.MathHelper.wrapDegrees(this.rotationYaw) - f1);
            f4 = 95.0F < f2 && f2 < 265.0F ? f1 - 180.0F : f1;
        }
        if (this.swingProgress > 0.0F) f4 = this.rotationYaw;
        if (!this.onGround) f = 0.0F;
        this.onGroundSpeedFactor += (f - this.onGroundSpeedFactor) * 0.3F;
        f5 = this.updateDistance(f4, f5);
        while (this.rotationYaw - this.prevRotationYaw < -180.0F) this.prevRotationYaw -= 360.0F;
        while (this.rotationYaw - this.prevRotationYaw >= 180.0F) this.prevRotationYaw += 360.0F;
        while (this.renderYawOffset - this.prevRenderYawOffset < -180.0F) this.prevRenderYawOffset -= 360.0F;
        while (this.renderYawOffset - this.prevRenderYawOffset >= 180.0F) this.prevRenderYawOffset += 360.0F;
        while (this.rotationPitch - this.prevRotationPitch < -180.0F) this.prevRotationPitch -= 360.0F;
        while (this.rotationPitch - this.prevRotationPitch >= 180.0F) this.prevRotationPitch += 360.0F;
        while (this.rotationYawHead - this.prevRotationYawHead < -180.0F) this.prevRotationYawHead -= 360.0F;
        while (this.rotationYawHead - this.prevRotationYawHead >= 180.0F) this.prevRotationYawHead += 360.0F;
        this.movedDistance += f5;
        if (this.isElytraFlying()) ++this.ticksElytraFlying;
        else this.ticksElytraFlying = 0;
    }
    private void sc_vanilla_updateActiveHand() {}

    /** EntityLivingBase.onEntityUpdate - suffocation, drowning, the hurt and death timers (and onDeathUpdate, which
     *  the engine calls back here), the potions, the last rotations - is the engine's base tick of a living thing */
    public void onEntityUpdate() {
        this.prevSwingProgress = this.swingProgress;
        if (sc_sim && sc_bound && !world.isRemote) slopcraft.forge.Sim.baseUpdate(this);
        this.firstUpdate = false;
    }

    /** the engine's death of a sim (after the engine's damage killed it): Forge's event, the killer's credit and the
     *  scoreboard are the engine's; the loot is the mod's, as vanilla's onDeath drops it */
    public void onDeath(DamageSource cause) {
        if (!sc_sim) return;                              // a view: the engine did it
        if (this.dead) return;
        if (!slopcraft.forge.Sim.death(this, cause)) return;   // a LivingDeathEvent handler said no
        this.dead = true;
        if (!this.world.isRemote) {
            net.minecraft.entity.Entity entity = cause == null ? null : cause.getTrueSource();
            int i = net.minecraftforge.common.ForgeHooks.getLootingLevel(this, entity, cause);
            this.captureDrops = true;
            this.capturedDrops.clear();
            if (this.canDropLoot() && this.world.getGameRules().getBoolean("doMobLoot")) this.dropLoot(this.recentlyHit > 0, i, cause);
            this.captureDrops = false;
            if (!net.minecraftforge.common.ForgeHooks.onLivingDrops(this, cause, this.capturedDrops, i, this.recentlyHit > 0))
                for (net.minecraft.entity.item.EntityItem item : this.capturedDrops) this.world.spawnEntity(item);
        }
    }

    /** vanilla's knockback: a view's motion goes back to the engine at once */
    public void knockBack(net.minecraft.entity.Entity entityIn, float strength, double xRatio, double zRatio) {
        sc_vanilla_knockBack(entityIn, strength, xRatio, zRatio);
        if (!sc_sim) sc_push();
    }
    private void sc_vanilla_knockBack(net.minecraft.entity.Entity entityIn, float strength, double xRatio, double zRatio) {}

    /** the arm's swing: a sim's is its own (and the tracking players see it); a view's is the engine's */
    public void swingArm(EnumHand hand) {
        if (sc_sim) sc_vanilla_swingArm(hand);
        else if (sc_bound && world != null) slopcraft.forge.Sim.prop(this, "swing", true, hand == EnumHand.OFF_HAND ? 1 : 0);
    }
    private void sc_vanilla_swingArm(EnumHand hand) {}

    @Override protected void sc_pulled(double[] v) {
        if (!sc_sim) {
            if (v.length >= 28) { moveStrafing = (float) v[26]; moveForward = (float) v[27]; }
            rotationYawHead = sc_yawHead;
            if (v.length >= 42) {
                renderYawOffset = (float) v[29]; prevRenderYawOffset = (float) v[30]; prevRotationYawHead = (float) v[31];
                limbSwing = (float) v[32]; limbSwingAmount = (float) v[33]; prevLimbSwingAmount = (float) v[34];
                swingProgress = (float) v[35]; prevSwingProgress = (float) v[36];
                prevRotationYaw = (float) v[40]; prevRotationPitch = (float) v[41];
            }
        } else if (v.length >= 42) {
            // the engine's base tick copied these to the last ones; the current ones are the sim's own
            prevRenderYawOffset = (float) v[30]; prevRotationYawHead = (float) v[31];
            prevRotationYaw = (float) v[40]; prevRotationPitch = (float) v[41];
        }
        if (v.length >= 42) { hurtTime = (int) v[37]; deathTime = (int) v[38]; maxHurtTime = (int) v[39]; }
        if (v.length >= 54) {
            recentlyHit = (int) v[50]; absorptionAmount = (float) v[51];
            if (!sc_sim) arrowHitTimer = (int) v[52];
            int ap = (int) v[53];
            net.minecraft.entity.Entity p = ap >= 0 ? slopcraft.forge.Peers.view(world, ap) : null;
            attackingPlayer = p instanceof net.minecraft.entity.player.EntityPlayer ? (net.minecraft.entity.player.EntityPlayer) p : null;
        }
    }

    public float getAbsorptionAmount() { return absorptionAmount; }
    public void setAbsorptionAmount(float amount) {
        if (amount < 0.0F) amount = 0.0F;
        this.absorptionAmount = amount;
        if (sc_bound && world != null && !world.isRemote) slopcraft.forge.Sim.prop(this, "absorption", true, amount);
    }

    public java.util.Random getRNG() { return rand; }

    /* ---- potions: an engine entity's are the engine's, a mod's own potion (IC2's radiation, Twilight Forest's
     * frost) included: the engine counts it down, sends it to the client and saves it under its registry id, and asks
     * slopcraft.forge.Potions what it does. An entity the engine does not have keeps its effects on the Java object,
     * ticked with it (sc_tickModPotions), as EntityLivingBase.updatePotionEffects would */
    private final java.util.Map<net.minecraft.potion.Potion, net.minecraft.potion.PotionEffect> sc_modPotions = new java.util.LinkedHashMap<>();

    private boolean sc_vanilla(net.minecraft.potion.Potion p) {
        if (p == null) return false;
        if (sc_bound) { int id = net.minecraft.potion.Potion.getIdFromPotion(p); return id >= 0 && id < 256; }
        return p.getRegistryName() != null && "minecraft".equals(p.getRegistryName().getNamespace());
    }

    public void addPotionEffect(net.minecraft.potion.PotionEffect effect) {
        if (effect == null || !isPotionApplicable(effect)) return;
        net.minecraft.potion.Potion p = effect.getPotion();
        if (sc_vanilla(p)) {
            slopcraft.forge.Engine.potion(this, 0, net.minecraft.potion.Potion.getIdFromPotion(p), effect.getDuration(), effect.getAmplifier(),
                                          effect.getIsAmbient(), effect.doesShowParticles());
            return;
        }
        net.minecraft.potion.PotionEffect had = sc_modPotions.get(p);
        if (had == null) { sc_modPotions.put(p, effect); p.applyAttributesModifiersToEntity(this, getAttributeMap(), effect.getAmplifier()); }
        else had.combine(effect);
    }

    public boolean isPotionActive(net.minecraft.potion.Potion potionIn) { return getActivePotionEffect(potionIn) != null; }

    public net.minecraft.potion.PotionEffect getActivePotionEffect(net.minecraft.potion.Potion potionIn) {
        if (potionIn == null) return null;
        if (!sc_vanilla(potionIn)) return sc_modPotions.get(potionIn);
        if (!sc_bound) return null;
        int[] r = slopcraft.forge.Engine.potion(this, 2, net.minecraft.potion.Potion.getIdFromPotion(potionIn), 0, 0, false, false);
        return r != null && r[0] != 0 ? new net.minecraft.potion.PotionEffect(potionIn, r[2], r[1]) : null;
    }

    public void removePotionEffect(net.minecraft.potion.Potion potionIn) { removeActivePotionEffect(potionIn); }

    public net.minecraft.potion.PotionEffect removeActivePotionEffect(net.minecraft.potion.Potion potioneffectin) {
        net.minecraft.potion.PotionEffect had = getActivePotionEffect(potioneffectin);
        if (had == null) return null;
        if (sc_vanilla(potioneffectin)) slopcraft.forge.Engine.potion(this, 1, net.minecraft.potion.Potion.getIdFromPotion(potioneffectin), 0, 0, false, false);
        else { sc_modPotions.remove(potioneffectin); potioneffectin.removeAttributesModifiersFromEntity(this, getAttributeMap(), had.getAmplifier()); }
        return had;
    }

    public java.util.Collection<net.minecraft.potion.PotionEffect> getActivePotionEffects() { return getActivePotionMap().values(); }

    public java.util.Map<net.minecraft.potion.Potion, net.minecraft.potion.PotionEffect> getActivePotionMap() {
        java.util.Map<net.minecraft.potion.Potion, net.minecraft.potion.PotionEffect> m = new java.util.LinkedHashMap<>();
        if (sc_bound)
            for (net.minecraft.potion.Potion p : net.minecraft.potion.Potion.REGISTRY) {
                if (!sc_vanilla(p)) continue;
                net.minecraft.potion.PotionEffect e = getActivePotionEffect(p);
                if (e != null) m.put(p, e);
            }
        m.putAll(sc_modPotions);
        return m;
    }

    public void clearActivePotions() {
        java.util.List<net.minecraft.potion.Potion> all = new java.util.ArrayList<>(getActivePotionMap().keySet());
        for (net.minecraft.potion.Potion p : all) removeActivePotionEffect(p);
    }

    public void curePotionEffects(ItemStack curativeItem) {
        if (world == null || world.isRemote) return;
        for (net.minecraft.potion.PotionEffect e : new java.util.ArrayList<>(getActivePotionEffects()))
            if (e.isCurativeItem(curativeItem)) removeActivePotionEffect(e.getPotion());
    }

    /** a tick of the mods' potions on this entity (PotionEffect.onUpdate runs performEffect when it is due) */
    public final void sc_tickModPotions() {
        if (sc_modPotions.isEmpty()) return;
        java.util.Iterator<java.util.Map.Entry<net.minecraft.potion.Potion, net.minecraft.potion.PotionEffect>> it = sc_modPotions.entrySet().iterator();
        while (it.hasNext()) {
            java.util.Map.Entry<net.minecraft.potion.Potion, net.minecraft.potion.PotionEffect> e = it.next();
            if (!e.getValue().onUpdate(this)) {
                it.remove();
                e.getKey().removeAttributesModifiersFromEntity(this, getAttributeMap(), e.getValue().getAmplifier());
            }
        }
    }

    /* ---- using items: a sim's is its own (a skeleton druid drawing its bow), and so is a player's use of a Forge
     * item (its onItemRightClick's setActiveHand: a scepter, a bow of the mod's), which vanilla's code runs on the
     * server's player (slopcraft.forge.Sim.tickUse / release); the engine keeps the use of its own items */
    private boolean sc_ownHand() { return sc_sim || !sc_bound || this instanceof net.minecraft.entity.player.EntityPlayer; }
    public EnumHand getActiveHand() { return sc_ownHand() ? sc_vanilla_getActiveHand() : EnumHand.MAIN_HAND; }
    private EnumHand sc_vanilla_getActiveHand() { return EnumHand.MAIN_HAND; }
    public void setActiveHand(EnumHand hand) {
        if (!sc_ownHand()) return;
        sc_vanilla_setActiveHand(hand);
        if (sc_bound && !sc_sim && world != null && world.isRemote) slopcraft.forge.Sim.clientUse(this, hand == EnumHand.OFF_HAND ? 1 : 0);
    }
    private void sc_vanilla_setActiveHand(EnumHand hand) {}
    public boolean isHandActive() { return sc_ownHand() && sc_vanilla_isHandActive(); }
    private boolean sc_vanilla_isHandActive() { return false; }
    public boolean isActiveItemStackBlocking() { return sc_ownHand() && sc_vanilla_isActiveItemStackBlocking(); }
    private boolean sc_vanilla_isActiveItemStackBlocking() { return false; }
    public ItemStack getActiveItemStack() { return sc_ownHand() ? this.activeItemStack : ItemStack.EMPTY; }
    public int getItemInUseCount() { return sc_ownHand() ? this.activeItemStackUseCount : 0; }
    public int getItemInUseMaxCount() { return sc_ownHand() && isHandActive() ? this.activeItemStack.getMaxItemUseDuration() - this.getItemInUseCount() : 0; }
    public void resetActiveHand() { if (sc_ownHand()) sc_vanilla_resetActiveHand(); }
    private void sc_vanilla_resetActiveHand() {}
    public void stopActiveHand() { if (sc_ownHand()) sc_vanilla_stopActiveHand(); }
    private void sc_vanilla_stopActiveHand() {}
    /** slopcraft.forge.Sim.tickUse: a server player's use of a Forge item, as vanilla's updateActiveHand counts it */
    public final void sc_tickActiveHand() { sc_vanilla_updateActiveHand(); }
    /** the engine's client ended the local player's use: its Java state goes with it */
    public final void sc_endUse() { resetActiveHand(); this.activeItemStack = ItemStack.EMPTY; this.activeItemStackUseCount = 0; }

    /* ---- equipment: the engine's, for a view and a sim alike. A sim's stacks are kept between the engine's changes,
     * so vanilla's identity tests (updateActiveHand's) and a mod's change to a held stack (shrink, damage) work: what
     * the Java did to one goes back when the sim is pushed (sc_flushEquipment). */
    private final ItemStack[] sc_eqStack = new ItemStack[6];
    private final byte[][] sc_eqBytes = new byte[6][];

    private static int sc_slot(EntityEquipmentSlot s) {
        return s.getSlotType() == EntityEquipmentSlot.Type.HAND ? s.getIndex() : 2 + s.getIndex();
    }

    /** a mob's equipment is the engine's: read from it, and set into it on the server (a client's view is told by the
     *  tracker) */
    public void setItemStackToSlot(EntityEquipmentSlot slotIn, ItemStack stack) {
        if (slotIn == null) return;
        if (sc_bound && world != null && !world.isRemote) {
            slopcraft.forge.Bridge.setEquipment(this, slotIn, stack);
            int i = sc_slot(slotIn);
            sc_eqStack[i] = null;
            sc_eqBytes[i] = null;
        } else if (!sc_bound) {
            int i = sc_slot(slotIn);
            sc_eqStack[i] = stack == null ? ItemStack.EMPTY : stack;
        }
    }
    public ItemStack getItemStackFromSlot(EntityEquipmentSlot slotIn) {
        if (slotIn == null) return ItemStack.EMPTY;
        int i = sc_slot(slotIn);
        if (!sc_bound || world == null) return sc_eqStack[i] == null ? ItemStack.EMPTY : sc_eqStack[i];
        if (!sc_sim) return slopcraft.forge.Bridge.equipment(this, slotIn);
        byte[] b = slopcraft.forge.Bridge.equipmentBytes(this, slotIn);
        if (sc_eqStack[i] != null && java.util.Arrays.equals(b, sc_eqBytes[i])) return sc_eqStack[i];
        sc_eqBytes[i] = b;
        sc_eqStack[i] = slopcraft.forge.Bridge.stackFromNbt(b);
        return sc_eqStack[i];
    }
    /** a sim's stacks the Java changed in place, back to the engine */
    public final void sc_flushEquipment() {
        if (!sc_sim || !sc_bound || world == null || world.isRemote) return;
        for (EntityEquipmentSlot s : EntityEquipmentSlot.values()) {
            int i = sc_slot(s);
            if (sc_eqStack[i] == null) continue;
            byte[] now = slopcraft.forge.Bridge.stackToNbt(sc_eqStack[i]);
            if (!java.util.Arrays.equals(now, sc_eqBytes[i] == null ? new byte[0] : sc_eqBytes[i])) {
                slopcraft.forge.Bridge.setEquipment(this, s, sc_eqStack[i]);
                sc_eqBytes[i] = now;
            }
        }
    }
    public Iterable<ItemStack> getArmorInventoryList() {
        java.util.List<ItemStack> l = new java.util.ArrayList<>(4);
        for (EntityEquipmentSlot s : EntityEquipmentSlot.values())
            if (s.getSlotType() == EntityEquipmentSlot.Type.ARMOR) l.add(getItemStackFromSlot(s));
        return l;
    }
    public Iterable<ItemStack> getHeldEquipment() { return java.util.Arrays.asList(getHeldItemMainhand(), getHeldItemOffhand()); }
    public Iterable<ItemStack> getEquipmentAndArmor() {
        java.util.List<ItemStack> l = new java.util.ArrayList<>(6);
        for (EntityEquipmentSlot s : EntityEquipmentSlot.values()) l.add(getItemStackFromSlot(s));
        return l;
    }
    public ItemStack getHeldItem(EnumHand hand) {
        return getItemStackFromSlot(hand == EnumHand.OFF_HAND ? EntityEquipmentSlot.OFFHAND : EntityEquipmentSlot.MAINHAND);
    }

    /** vanilla's: the armour attribute's value, which the engine's instance gives with the equipment's modifiers in
     *  it; a Java map of its own (not bound, or no armour attribute in the engine) has no equipment applied, so the
     *  armour pieces are added up instead */
    public int getTotalArmorValue() {
        IAttributeInstance a = getEntityAttribute(SharedMonsterAttributes.ARMOR);
        int n = a == null ? 0 : net.minecraft.util.math.MathHelper.floor(a.getAttributeValue());
        if (sc_bound && slopcraft.forge.Engine.attribute(this, "generic.armor", slopcraft.forge.Engine.ATTR_REGISTERED, 0.0D) == 1.0D) return n;
        for (ItemStack s : getArmorInventoryList())
            if (!s.isEmpty() && s.getItem() instanceof net.minecraft.item.ItemArmor) n += ((net.minecraft.item.ItemArmor) s.getItem()).damageReduceAmount;
        return sc_sim ? n : Math.max(n, 0);
    }

    /** the arrows stuck in it, as the engine counts them (LayerArrow draws them) */
    public final int getArrowCountInEntity() { return slopcraft.forge.Engine.entityInt(this, "arrows_in", false, 0); }
    /** the engine's count of the ticks it has glided (ModelBiped asks it for the elytra pose, a mod for its own) */
    public int getTicksElytraFlying() { return slopcraft.forge.Engine.entityInt(this, "ticks_elytra_flying", false, 0); }

    @Override public boolean hasCapability(net.minecraftforge.common.capabilities.Capability<?> capability, net.minecraft.util.EnumFacing facing) {
        return capability == net.minecraftforge.items.CapabilityItemHandler.ITEM_HANDLER_CAPABILITY || super.hasCapability(capability, facing);
    }
    @Override @SuppressWarnings("unchecked")
    public <T> T getCapability(net.minecraftforge.common.capabilities.Capability<T> capability, net.minecraft.util.EnumFacing facing) {
        if (capability == net.minecraftforge.items.CapabilityItemHandler.ITEM_HANDLER_CAPABILITY) {
            if (facing == null) return (T) joinedHandler;
            else if (facing.getAxis().isVertical()) return (T) handHandler;
            else if (facing.getAxis().isHorizontal()) return (T) armorHandler;
        }
        return super.getCapability(capability, facing);
    }

    /** a status a server sent: the engine's client already did vanilla's part */
    public void handleStatusUpdate(byte id) {}

    /** a client's copy of a sim pushes nothing about: the engine's client already moved the entities it touches */
    protected void collideWithNearbyEntities() {
        if (world != null && world.isRemote) return;
        sc_vanilla_collideWithNearbyEntities();
    }
    private void sc_vanilla_collideWithNearbyEntities() {}

    public final boolean sc_isJumping() { return isJumping; }

    @Override public double sc_virt(int op, int i0, int i1, int i2, double d0, double d1, double d2, String s) {
        switch (op) {
            case slopcraft.forge.Sim.V_POTION_OK: {
                net.minecraft.potion.Potion p = net.minecraft.potion.Potion.getPotionById(i0);
                return p == null || isPotionApplicable(new net.minecraft.potion.PotionEffect(p, Math.max(1, i1), i2)) ? 1 : 0;
            }
            case slopcraft.forge.Sim.V_ATTRIBUTE: return getCreatureAttribute().ordinal();
            case slopcraft.forge.Sim.V_BREATHE: return canBreatheUnderwater() ? 1 : 0;
            case slopcraft.forge.Sim.V_IS_CHILD: return isChild() ? 1 : 0;
            case slopcraft.forge.Sim.V_VOLUME: return getSoundVolume();
            case slopcraft.forge.Sim.V_PITCH: return getSoundPitch();
            case slopcraft.forge.Sim.V_KNOCKBACK: knockBack(slopcraft.forge.Peers.view(world, i0), (float) d0, d1, d2); return 0;
            case slopcraft.forge.Sim.V_DEATH: onDeath(slopcraft.forge.Sim.source(world, s, i0, i1, i2)); return 0;
            case slopcraft.forge.Sim.V_DEATH_UPDATE: onDeathUpdate(); return 0;
            default: return super.sc_virt(op, i0, i1, i2, d0, d1, d2, s);
        }
    }

    @Override public String sc_virtS(int op, int i0, int i1, int i2, String s) {
        net.minecraft.util.SoundEvent e;
        switch (op) {
            case slopcraft.forge.Sim.VS_HURT: e = getHurtSound(slopcraft.forge.Sim.source(world, s, i0, i1, i2)); break;
            case slopcraft.forge.Sim.VS_DEATH: e = getDeathSound(); break;
            default: return super.sc_virtS(op, i0, i1, i2, s);
        }
        return e == null || e.getRegistryName() == null ? "" : e.getRegistryName().toString();
    }
}
