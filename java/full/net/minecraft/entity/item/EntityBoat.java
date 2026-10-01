/* net.minecraft.entity.item.EntityBoat, bridged (see Entity for the view model): the engine runs the boat; a mod's
 * boat (IndustrialCraft's rubber and carbon ones) is a view of it, and the wood type it sets is kept on the view.
 * The rest of vanilla's members that are not written here - its collision box, what it says about being pushed and
 * hit, its paddles, its passengers' places - run as vanilla's own bodies (java/tools/Transplant.java, "stubs" in
 * transplant-classes.txt), over the data parameters and the paddle array declared here. */
package net.minecraft.entity.item;

import net.minecraft.entity.Entity;
import net.minecraft.nbt.NBTTagCompound;
import net.minecraft.world.World;

public class EntityBoat extends Entity {
    /* vanilla's data parameters, in vanilla's order (their ids follow Entity's), which vanilla's bodies of the
     * paddle state read and entityInit registers */
    private static final net.minecraft.network.datasync.DataParameter<Integer> TIME_SINCE_HIT =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityBoat.class, net.minecraft.network.datasync.DataSerializers.VARINT);
    private static final net.minecraft.network.datasync.DataParameter<Integer> FORWARD_DIRECTION =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityBoat.class, net.minecraft.network.datasync.DataSerializers.VARINT);
    private static final net.minecraft.network.datasync.DataParameter<Float> DAMAGE_TAKEN =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityBoat.class, net.minecraft.network.datasync.DataSerializers.FLOAT);
    private static final net.minecraft.network.datasync.DataParameter<Integer> BOAT_TYPE =
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityBoat.class, net.minecraft.network.datasync.DataSerializers.VARINT);
    @SuppressWarnings("unchecked")
    private static final net.minecraft.network.datasync.DataParameter<Boolean>[] DATA_ID_PADDLE = new net.minecraft.network.datasync.DataParameter[] {
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityBoat.class, net.minecraft.network.datasync.DataSerializers.BOOLEAN),
        net.minecraft.network.datasync.EntityDataManager.createKey(EntityBoat.class, net.minecraft.network.datasync.DataSerializers.BOOLEAN)};
    private final float[] paddlePositions = new float[2];
    private Type sc_type = Type.OAK;

    public EntityBoat(World worldIn) {
        super(worldIn);
        this.preventEntitySpawning = true;
        this.setSize(1.375F, 0.5625F);
    }

    public EntityBoat(World worldIn, double x, double y, double z) {
        this(worldIn);
        this.setPosition(x, y, z);
    }

    protected void entityInit() {
        this.dataManager.register(TIME_SINCE_HIT, 0);
        this.dataManager.register(FORWARD_DIRECTION, 1);
        this.dataManager.register(DAMAGE_TAKEN, 0.0F);
        this.dataManager.register(BOAT_TYPE, Type.OAK.ordinal());
        for (net.minecraft.network.datasync.DataParameter<Boolean> p : DATA_ID_PADDLE) this.dataManager.register(p, false);
    }
    protected void readEntityFromNBT(NBTTagCompound compound) {}
    protected void writeEntityToNBT(NBTTagCompound compound) {}

    /* the hit animation, the engine boat's (EntityBoat's TIME_SINCE_HIT, FORWARD_DIRECTION, DAMAGE_TAKEN) */
    public int getTimeSinceHit() { return slopcraft.forge.Engine.entityInt(this, "boat.time_since_hit", false, 0); }
    public int getForwardDirection() { return slopcraft.forge.Engine.entityInt(this, "boat.forward_direction", false, 0); }
    public float getDamageTaken() { return slopcraft.forge.Engine.entityFloat(this, "boat.damage"); }
    public void setTimeSinceHit(int t) { slopcraft.forge.Engine.entityInt(this, "boat.time_since_hit", true, t); }
    public void setForwardDirection(int d) { slopcraft.forge.Engine.entityInt(this, "boat.forward_direction", true, d); }
    public void setDamageTaken(float damageTaken) { slopcraft.forge.Engine.setEntityFloat(this, "boat.damage", damageTaken); }

    /** EntityBoat.updateFallState, as vanilla has it: what a mod's boat's super.updateFallState runs (its own
     *  isRiding decides, as it does in vanilla - IndustrialCraft's carbon boat answers true so that it never breaks) */
    @Override
    protected void updateFallState(double y, boolean onGroundIn, net.minecraft.block.state.IBlockState state, net.minecraft.util.math.BlockPos pos) {
        if (this.isRiding()) return;
        if (onGroundIn) {
            if (this.fallDistance > 3.0F) {
                if (slopcraft.forge.Engine.entityInt(this, "boat.status", false, 0) != 3) { this.fallDistance = 0.0F; return; }   // Status.ON_LAND
                this.fall(this.fallDistance, 1.0F);
                if (!this.world.isRemote && !this.isDead) {
                    this.setDead();
                    if (this.world.getGameRules().getBoolean("doEntityDrops")) {
                        for (int i = 0; i < 3; ++i)
                            this.entityDropItem(new net.minecraft.item.ItemStack(net.minecraft.item.Item.getItemFromBlock(net.minecraft.init.Blocks.PLANKS), 1, this.getBoatType().getMetadata()), 0.0F);
                        for (int j = 0; j < 2; ++j) this.dropItemWithOffset(net.minecraft.init.Items.STICK, 1, 0.0F);
                    }
                }
            }
            this.fallDistance = 0.0F;
        } else if (this.world.getBlockState(new net.minecraft.util.math.BlockPos(this).down()).getMaterial() != net.minecraft.block.material.Material.WATER && y < 0.0D) {
            this.fallDistance = (float) ((double) this.fallDistance - y);
        }
    }

    public void setBoatType(Type boatType) { this.sc_type = boatType == null ? Type.OAK : boatType; }
    public Type getBoatType() { return this.sc_type; }

    public enum Type {
        OAK(0, "oak"),
        SPRUCE(1, "spruce"),
        BIRCH(2, "birch"),
        JUNGLE(3, "jungle"),
        ACACIA(4, "acacia"),
        DARK_OAK(5, "dark_oak");

        private final String name;
        private final int metadata;

        Type(int metadataIn, String nameIn) { this.name = nameIn; this.metadata = metadataIn; }

        public String getName() { return this.name; }
        public int getMetadata() { return this.metadata; }
        public String toString() { return this.name; }

        public static Type byId(int id) { Type[] v = values(); return id < 0 || id >= v.length ? v[0] : v[id]; }

        public static Type getTypeFromString(String nameIn) {
            for (Type t : values()) if (t.getName().equals(nameIn)) return t;
            return values()[0];
        }
    }
}
