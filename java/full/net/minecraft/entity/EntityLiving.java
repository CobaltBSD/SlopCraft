/* net.minecraft.entity.EntityLiving, bridged (see Entity for views and sims). A mob of a Forge mod's own class is a
 * sim: its AI is its own - the tasks its initEntityAI adds, the target tasks, the path finder, the move, look and
 * jump helpers, the body helper - and runs as vanilla's EntityLiving runs it, every member not written here having
 * vanilla's body (java/tools/Transplant.java). A view of a mob the engine runs (a vanilla zombie) has the same task
 * lists, made by the same constructor, but the engine runs its AI: its attack target is the engine's.
 * initEntityAI runs when vanilla's constructor runs it: on the logical server. */
package net.minecraft.entity;

import net.minecraft.entity.ai.EntityAITasks;
import net.minecraft.item.ItemStack;
import net.minecraft.network.datasync.DataParameter;
import net.minecraft.network.datasync.DataSerializers;
import net.minecraft.network.datasync.EntityDataManager;
import net.minecraft.world.World;

public abstract class EntityLiving extends EntityLivingBase {
    private static final DataParameter<Byte> AI_FLAGS = EntityDataManager.createKey(EntityLiving.class, DataSerializers.BYTE);

    private final net.minecraft.entity.ai.EntityLookHelper lookHelper;
    private final EntityBodyHelper bodyHelper;
    public final EntityAITasks tasks;
    public final EntityAITasks targetTasks;
    private EntityLivingBase attackTarget;
    private final net.minecraft.entity.ai.EntitySenses senses;
    private final net.minecraft.util.NonNullList<ItemStack> inventoryHands = net.minecraft.util.NonNullList.withSize(2, ItemStack.EMPTY);
    protected float[] inventoryHandsDropChances = new float[2];
    private final net.minecraft.util.NonNullList<ItemStack> inventoryArmor = net.minecraft.util.NonNullList.withSize(4, ItemStack.EMPTY);
    protected float[] inventoryArmorDropChances = new float[4];
    private final java.util.Map<net.minecraft.pathfinding.PathNodeType, Float> mapPathPriority = new java.util.EnumMap<>(net.minecraft.pathfinding.PathNodeType.class);

    public EntityLiving(World worldIn) {
        super(worldIn);
        this.tasks = new EntityAITasks(worldIn != null && worldIn.profiler != null ? worldIn.profiler : null);
        this.targetTasks = new EntityAITasks(worldIn != null && worldIn.profiler != null ? worldIn.profiler : null);
        this.lookHelper = new net.minecraft.entity.ai.EntityLookHelper(this);
        this.moveHelper = new net.minecraft.entity.ai.EntityMoveHelper(this);
        this.jumpHelper = new net.minecraft.entity.ai.EntityJumpHelper(this);
        this.bodyHelper = this.createBodyHelper();
        this.navigator = this.createNavigator(worldIn);
        this.senses = new net.minecraft.entity.ai.EntitySenses(this);
        java.util.Arrays.fill(this.inventoryArmorDropChances, 0.085F);
        java.util.Arrays.fill(this.inventoryHandsDropChances, 0.085F);
        if (worldIn != null && !worldIn.isRemote) this.initEntityAI();
    }

    protected void entityInit() {
        super.entityInit();
        this.dataManager.register(AI_FLAGS, (byte) 0);
    }

    /** the mob's target: a sim's own (vanilla's, with Forge's LivingSetAttackTargetEvent); a view's the engine's */
    public EntityLivingBase getAttackTarget() {
        if (sc_sim || !sc_bound || world == null) return this.attackTarget;
        net.minecraft.entity.Entity e = slopcraft.forge.Sim.related(this, 2);
        return e instanceof EntityLivingBase ? (EntityLivingBase) e : null;
    }
    public void setAttackTarget(EntityLivingBase entitylivingbaseIn) {
        if (sc_sim || !sc_bound || world == null) sc_vanilla_setAttackTarget(entitylivingbaseIn);
        else if (!world.isRemote) slopcraft.forge.Sim.setRelated(this, 2, entitylivingbaseIn);
    }
    private void sc_vanilla_setAttackTarget(EntityLivingBase entitylivingbaseIn) {}

    /** a status a server sent: the engine's client already did vanilla's part */
    public void handleStatusUpdate(byte id) {}

    @Override public double sc_virt(int op, int i0, int i1, int i2, double d0, double d1, double d2, String s) {
        switch (op) {
            case slopcraft.forge.Sim.V_CAN_DESPAWN: return canDespawn() ? 1 : 0;
            case slopcraft.forge.Sim.V_XP: {
                net.minecraft.entity.Entity p = slopcraft.forge.Peers.view(world, i0);
                return getExperiencePoints(p instanceof net.minecraft.entity.player.EntityPlayer ? (net.minecraft.entity.player.EntityPlayer) p : null);
            }
            case slopcraft.forge.Sim.V_SPAWN_HERE: return getCanSpawnHere() ? 1 : 0;
            case slopcraft.forge.Sim.V_NOT_COLLIDING: return isNotColliding() ? 1 : 0;
            case slopcraft.forge.Sim.V_MAX_IN_CHUNK: return getMaxSpawnedInChunk();
            case slopcraft.forge.Sim.V_TALK: return getTalkInterval();
            case slopcraft.forge.Sim.V_LEASH: {
                net.minecraft.entity.Entity p = slopcraft.forge.Peers.view(world, i0);
                return p instanceof net.minecraft.entity.player.EntityPlayer && canBeLeashedTo((net.minecraft.entity.player.EntityPlayer) p) ? 1 : 0;
            }
            default: return super.sc_virt(op, i0, i1, i2, d0, d1, d2, s);
        }
    }

    @Override public String sc_virtS(int op, int i0, int i1, int i2, String s) {
        switch (op) {
            case slopcraft.forge.Sim.VS_AMBIENT: {
                net.minecraft.util.SoundEvent e = getAmbientSound();
                return e == null || e.getRegistryName() == null ? "" : e.getRegistryName().toString();
            }
            case slopcraft.forge.Sim.VS_LOOT: {
                net.minecraft.util.ResourceLocation r = getLootTable();
                return r == null ? "" : r.toString();
            }
            default: return super.sc_virtS(op, i0, i1, i2, s);
        }
    }

    /* vanilla's EntityLiving keeps the equipment itself; here it is the engine's (EntityLivingBase) */
    @Override public ItemStack getItemStackFromSlot(net.minecraft.inventory.EntityEquipmentSlot slotIn) { return super.getItemStackFromSlot(slotIn); }
    @Override public void setItemStackToSlot(net.minecraft.inventory.EntityEquipmentSlot slotIn, ItemStack stack) { super.setItemStackToSlot(slotIn, stack); }
    @Override public Iterable<ItemStack> getArmorInventoryList() { return super.getArmorInventoryList(); }
    @Override public Iterable<ItemStack> getHeldEquipment() { return super.getHeldEquipment(); }

    /** the engine's left-handedness of the mob (which hand LayerHeldItem draws the main hand item in) */
    public boolean isLeftHanded() { return slopcraft.forge.Engine.entityInt(this, "left_handed", false, 0) != 0; }
    public net.minecraft.util.EnumHandSide getPrimaryHand() { return this.isLeftHanded() ? net.minecraft.util.EnumHandSide.LEFT : net.minecraft.util.EnumHandSide.RIGHT; }
}
