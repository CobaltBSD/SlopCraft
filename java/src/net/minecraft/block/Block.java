/* Minecraft 1.12.2 Block with the Forge 1.12.2 additions, written from scratch for SlopCraft.
 *
 * Two kinds of instances exist:
 *  - wrappers for the engine's vanilla blocks (sc_vanilla), created by slopcraft.forge.Registrar from the engine's
 *    registry; their state-dependent answers (opacity, light, boxes, ...) come from the engine;
 *  - mod blocks, registered through RegistryEvent.Register<Block>: slopcraft.forge.Registrar registers them with the
 *    engine (a dynamic id, their properties and per-state tables) and the engine calls back into the overridden
 *    methods through slopcraft.forge.BlockBridge.
 * The defaults below follow vanilla Block / Forge's patched Block. */
package net.minecraft.block;

import java.util.*;
import javax.annotation.Nullable;
import com.google.common.base.Predicate;
import net.minecraft.block.material.*;
import net.minecraft.block.properties.IProperty;
import net.minecraft.block.state.*;
import net.minecraft.client.particle.ParticleManager;
import net.minecraft.client.util.ITooltipFlag;
import net.minecraft.creativetab.CreativeTabs;
import net.minecraft.enchantment.EnchantmentHelper;
import net.minecraft.entity.*;
import net.minecraft.entity.item.EntityItem;
import net.minecraft.entity.item.EntityXPOrb;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.init.Blocks;
import net.minecraft.init.Enchantments;
import net.minecraft.init.Items;
import net.minecraft.item.*;
import net.minecraft.pathfinding.PathNodeType;
import net.minecraft.stats.StatList;
import net.minecraft.tileentity.TileEntity;
import net.minecraft.util.*;
import net.minecraft.util.math.*;
import net.minecraft.util.registry.RegistryNamespacedDefaultedByKey;
import net.minecraft.util.text.translation.I18n;
import net.minecraft.world.*;
import net.minecraftforge.common.EnumPlantType;
import net.minecraftforge.common.IPlantable;
import net.minecraftforge.common.util.ForgeDirection;
import slopcraft.forge.Native;

public class Block extends net.minecraftforge.registries.IForgeRegistryEntry.Impl<Block> {
    public static final RegistryNamespacedDefaultedByKey<ResourceLocation, Block> REGISTRY = new RegistryNamespacedDefaultedByKey<>(new ResourceLocation("air"));
    public static final net.minecraft.util.ObjectIntIdentityMap<IBlockState> BLOCK_STATE_IDS = new net.minecraft.util.ObjectIntIdentityMap<>();
    public static final AxisAlignedBB FULL_BLOCK_AABB = new AxisAlignedBB(0.0D, 0.0D, 0.0D, 1.0D, 1.0D, 1.0D);
    @Nullable public static final AxisAlignedBB NULL_AABB = null;
    private CreativeTabs displayOnCreativeTab;
    protected boolean fullBlock;
    protected int lightOpacity;
    protected boolean translucent;
    protected int lightValue;
    protected boolean useNeighborBrightness;
    protected float blockHardness;
    protected float blockResistance;
    protected boolean enableStats = true;
    protected boolean needsRandomTick;
    protected boolean hasTileEntity;
    protected SoundType blockSoundType = SoundType.STONE;
    public float blockParticleGravity = 1.0F;
    protected final Material material;
    protected final MapColor blockMapColor;
    public float slipperiness = 0.6F;
    protected final BlockStateContainer blockState;
    private IBlockState defaultBlockState;
    private String translationKey;
    /* Forge */
    protected static ThreadLocal<EntityPlayer> harvesters = new ThreadLocal<>();
    protected static final Random RANDOM = new Random();
    private String[] harvestTool = new String[16];
    private int[] harvestLevel = new int[16];
    protected ThreadLocal<EntityPlayer> captureDrops = new ThreadLocal<>();
    public final net.minecraftforge.registries.IRegistryDelegate<Block> delegate = new net.minecraftforge.registries.RegistryDelegate<>(this, Block.class);

    /* ---- SlopCraft engine binding ---- */
    public int sc_id = -1;                 /* engine block id, -1 until registered */
    public boolean sc_vanilla;              /* wraps an engine vanilla block */
    public IBlockState[] sc_byC;            /* engine state index -> state */
    public String sc_owner;                 /* mod id that registered it */
    public long sc_overrides;               /* slopcraft.forge.BlockBridge.O_* bits */
    public static slopcraft.forge.Registrar.VanillaBlockInfo sc_wrapping;

    public static int getIdFromBlock(Block b) { return b == null ? 0 : b.sc_id < 0 ? REGISTRY.getIDForObject(b) : b.sc_id; }
    public static int getStateId(IBlockState s) { Block b = s.getBlock(); return getIdFromBlock(b) + (b.getMetaFromState(s) << 12); }
    public static Block getBlockById(int id) { return REGISTRY.getObjectById(id); }
    public static IBlockState getStateById(int id) { return getBlockById(id & 4095).getStateFromMeta(id >> 12 & 15); }
    public static Block getBlockFromItem(@Nullable Item item) { return item instanceof ItemBlock ? ((ItemBlock) item).getBlock() : Blocks.AIR; }
    @Nullable public static Block getBlockFromName(String name) {
        ResourceLocation rl = new ResourceLocation(name);
        if (REGISTRY.containsKey(rl)) return REGISTRY.getObject(rl);
        try { return REGISTRY.getObjectById(Integer.parseInt(name)); } catch (NumberFormatException e) { return null; }
    }

    public Block(Material material, MapColor mapColor) {
        slopcraft.forge.Registrar.VanillaBlockInfo wrap = sc_wrapping;
        sc_wrapping = null;
        this.material = material;
        this.blockMapColor = mapColor;
        if (wrap != null) {
            sc_vanilla = true;
            sc_id = wrap.id;
            blockState = wrap.container(this);
            defaultBlockState = wrap.defaultState(blockState);
            wrap.apply(this);
            translationKey = wrap.translationKey;
            fullBlock = wrap.fullBlock;
            lightOpacity = wrap.lightOpacity;
            translucent = wrap.translucent;
            return;
        }
        blockState = createBlockState();
        setDefaultState(blockState.getBaseState());
        fullBlock = getDefaultState().isOpaqueCube();
        lightOpacity = fullBlock ? 255 : 0;
        translucent = !material.blocksLight();
    }
    protected Block(Material material) { this(material, material.getMaterialMapColor()); }

    /* engine queries for wrapped vanilla blocks */
    protected final int sc_q(IBlockState s, int what) { return Native.blockQuery(((slopcraft.forge.SCBlockState) s).sc_id(), what); }

    public boolean isTopSolid(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_TOP_SOLID) != 0 : s.getMaterial().isOpaque() && s.isFullCube(); }
    @Deprecated public boolean isFullBlock(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_FULL_BLOCK) != 0 : fullBlock; }
    @Deprecated public boolean canEntitySpawn(IBlockState s, Entity e) { return true; }
    @Deprecated public int getLightOpacity(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_OPACITY) : lightOpacity; }
    @Deprecated public boolean isTranslucent(IBlockState s) { return translucent; }
    @Deprecated public int getLightValue(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_LIGHT) : lightValue; }
    @Deprecated public boolean getUseNeighborBrightness(IBlockState s) { return useNeighborBrightness; }
    @Deprecated public Material getMaterial(IBlockState s) { return material; }
    @Deprecated public MapColor getMapColor(IBlockState s, IBlockAccess w, BlockPos pos) { return blockMapColor; }
    @Deprecated public IBlockState getStateFromMeta(int meta) {
        if (sc_vanilla) return slopcraft.forge.WorldBridge.state(Native.blockStateFromMeta(sc_id, meta));
        return getDefaultState();
    }
    public int getMetaFromState(IBlockState s) {
        if (sc_vanilla) return Native.blockQuery(((slopcraft.forge.SCBlockState) s).sc_id(), Native.Q_META);
        if (s.getPropertyKeys().isEmpty()) return 0;
        throw new IllegalArgumentException("Don't know how to convert " + s + " back into data...");
    }
    @Deprecated public IBlockState getActualState(IBlockState s, IBlockAccess w, BlockPos pos) {
        if (sc_vanilla && w instanceof World) return slopcraft.forge.WorldBridge.state(Native.actualState(((World) w).provider.getDimension(), pos.getX(), pos.getY(), pos.getZ()));
        return s;
    }
    @Deprecated public IBlockState withRotation(IBlockState s, Rotation r) { return s; }
    @Deprecated public IBlockState withMirror(IBlockState s, Mirror m) { return s; }

    protected Block setSoundType(SoundType t) { blockSoundType = t; return this; }
    protected Block setLightOpacity(int o) { lightOpacity = o; return this; }
    protected Block setLightLevel(float v) { lightValue = (int) (15.0F * v); return this; }
    protected Block setResistance(float r) { blockResistance = r * 3.0F; return this; }
    protected static boolean isExceptionBlockForAttaching(Block b) {
        return b instanceof BlockShulkerBox || b instanceof BlockLeaves || b instanceof BlockTrapDoor || b == Blocks.BEACON || b == Blocks.CAULDRON || b == Blocks.GLASS || b == Blocks.GLOWSTONE || b == Blocks.ICE || b == Blocks.SEA_LANTERN || b == Blocks.STAINED_GLASS;
    }
    protected static boolean isExceptBlockForAttachWithPiston(Block b) { return isExceptionBlockForAttaching(b) || b == Blocks.PISTON || b == Blocks.STICKY_PISTON || b == Blocks.PISTON_HEAD; }
    @Deprecated public boolean isBlockNormalCube(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_BLOCK_NORMAL_CUBE) != 0 : s.getMaterial().blocksMovement() && s.isFullCube(); }
    @Deprecated public boolean isNormalCube(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_NORMAL_CUBE) != 0 : s.getMaterial().isOpaque() && s.isFullCube() && !s.canProvidePower(); }
    @Deprecated public boolean causesSuffocation(IBlockState s) { return blockState.getBaseState().getMaterial().blocksMovement() && blockState.getBaseState().isFullCube(); }
    @Deprecated public boolean isFullCube(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_FULL_CUBE) != 0 : true; }
    @Deprecated public boolean hasCustomBreakingProgress(IBlockState s) { return false; }
    public boolean isPassable(IBlockAccess w, BlockPos pos) { return !material.blocksMovement(); }
    @Deprecated public EnumBlockRenderType getRenderType(IBlockState s) { return sc_vanilla ? EnumBlockRenderType.values()[sc_q(s, Native.Q_RENDER_TYPE)] : EnumBlockRenderType.MODEL; }
    public boolean isReplaceable(IBlockAccess w, BlockPos pos) { return w.getBlockState(pos).getMaterial().isReplaceable(); }
    protected Block setHardness(float h) { blockHardness = h; if (blockResistance < h * 5.0F) blockResistance = h * 5.0F; return this; }
    protected Block setBlockUnbreakable() { setHardness(-1.0F); return this; }
    @Deprecated public float getBlockHardness(IBlockState s, World w, BlockPos pos) { return blockHardness; }
    protected Block setTickRandomly(boolean b) { needsRandomTick = b; return this; }
    public boolean getTickRandomly() { return needsRandomTick; }
    @Deprecated public boolean hasTileEntity() { return hasTileEntity; }
    @Deprecated public AxisAlignedBB getBoundingBox(IBlockState s, IBlockAccess w, BlockPos pos) {
        if (sc_vanilla) { AxisAlignedBB b = slopcraft.forge.WorldBridge.box(Native.blockBox(((slopcraft.forge.SCBlockState) s).sc_id(), 0, dim(w), pos.getX(), pos.getY(), pos.getZ())); return b == null ? FULL_BLOCK_AABB : b; }
        return FULL_BLOCK_AABB;
    }
    protected static int dim(IBlockAccess w) { return w instanceof World ? ((World) w).provider.getDimension() : 0; }
    @Deprecated public int getPackedLightmapCoords(IBlockState s, IBlockAccess w, BlockPos pos) {
        int light = w.getCombinedLight(pos, s.getLightValue(w, pos));
        if (light == 0 && s.getBlock() instanceof BlockSlab) light = w.getCombinedLight(pos.down(), s.getLightValue(w, pos));
        return light;
    }
    @Deprecated public boolean shouldSideBeRendered(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing side) {
        AxisAlignedBB bb = s.getBoundingBox(w, pos);
        switch (side) {
            case DOWN: if (bb.minY > 0.0D) return true; break;
            case UP: if (bb.maxY < 1.0D) return true; break;
            case NORTH: if (bb.minZ > 0.0D) return true; break;
            case SOUTH: if (bb.maxZ < 1.0D) return true; break;
            case WEST: if (bb.minX > 0.0D) return true; break;
            case EAST: if (bb.maxX < 1.0D) return true; break;
        }
        return !w.getBlockState(pos.offset(side)).doesSideBlockRendering(w, pos.offset(side), side.getOpposite());
    }
    @Deprecated public BlockFaceShape getBlockFaceShape(IBlockAccess w, IBlockState s, BlockPos pos, EnumFacing side) {
        if (sc_vanilla) return BlockFaceShape.values()[Native.blockFaceShape(((slopcraft.forge.SCBlockState) s).sc_id(), dim(w), pos.getX(), pos.getY(), pos.getZ(), side.getIndex())];
        return BlockFaceShape.SOLID;
    }
    @Deprecated public AxisAlignedBB getSelectedBoundingBox(IBlockState s, World w, BlockPos pos) { return s.getBoundingBox(w, pos).offset(pos); }
    @Deprecated public void addCollisionBoxToList(IBlockState s, World w, BlockPos pos, AxisAlignedBB mask, List<AxisAlignedBB> list, @Nullable Entity e, boolean actual) {
        addCollisionBoxToList(pos, mask, list, s.getCollisionBoundingBox(w, pos));
    }
    protected static void addCollisionBoxToList(BlockPos pos, AxisAlignedBB mask, List<AxisAlignedBB> list, @Nullable AxisAlignedBB box) {
        if (box != NULL_AABB) { AxisAlignedBB b = box.offset(pos); if (mask.intersects(b)) list.add(b); }
    }
    @Deprecated @Nullable public AxisAlignedBB getCollisionBoundingBox(IBlockState s, IBlockAccess w, BlockPos pos) {
        if (sc_vanilla) return slopcraft.forge.WorldBridge.box(Native.blockBox(((slopcraft.forge.SCBlockState) s).sc_id(), 1, dim(w), pos.getX(), pos.getY(), pos.getZ()));
        return s.getBoundingBox(w, pos);
    }
    @Deprecated public boolean isOpaqueCube(IBlockState s) { return sc_vanilla ? sc_q(s, Native.Q_OPAQUE) != 0 : true; }
    public boolean canCollideCheck(IBlockState s, boolean hitIfLiquid) { return isCollidable(); }
    public boolean isCollidable() { return true; }
    public void randomTick(World w, BlockPos pos, IBlockState s, Random r) { updateTick(w, pos, s, r); }
    public void updateTick(World w, BlockPos pos, IBlockState s, Random r) {}
    public void randomDisplayTick(IBlockState s, World w, BlockPos pos, Random r) {}
    public void onPlayerDestroy(World w, BlockPos pos, IBlockState s) {}
    @Deprecated public void neighborChanged(IBlockState s, World w, BlockPos pos, Block from, BlockPos fromPos) {}
    public int tickRate(World w) { return 10; }
    public void onBlockAdded(World w, BlockPos pos, IBlockState s) {}
    public void breakBlock(World w, BlockPos pos, IBlockState s) {
        if (hasTileEntity(s) && !(this instanceof BlockContainer)) w.removeTileEntity(pos);
    }
    public int quantityDropped(Random r) { return 1; }
    public Item getItemDropped(IBlockState s, Random r, int fortune) { return Item.getItemFromBlock(this); }
    @Deprecated public float getPlayerRelativeBlockHardness(IBlockState s, EntityPlayer p, World w, BlockPos pos) { return net.minecraftforge.common.ForgeHooks.blockStrength(s, p, w, pos); }
    public final void dropBlockAsItem(World w, BlockPos pos, IBlockState s, int fortune) { dropBlockAsItemWithChance(w, pos, s, 1.0F, fortune); }
    public void dropBlockAsItemWithChance(World w, BlockPos pos, IBlockState s, float chance, int fortune) {
        if (w.isRemote || w.restoringBlockSnapshots) return;
        NonNullList<ItemStack> drops = NonNullList.create();
        getDrops(drops, w, pos, s, fortune);
        chance = net.minecraftforge.event.ForgeEventFactory.fireBlockHarvesting(drops, w, pos, s, fortune, chance, false, harvesters.get());
        for (ItemStack d : drops) if (w.rand.nextFloat() <= chance) spawnAsEntity(w, pos, d);
    }
    public static void spawnAsEntity(World w, BlockPos pos, ItemStack stack) {
        if (w.isRemote || stack.isEmpty() || !w.getGameRules().getBoolean("doTileDrops") || w.restoringBlockSnapshots) return;
        if (captureDropsFor(w, pos, stack)) return;
        float f = 0.5F;
        double dx = w.rand.nextFloat() * f + 0.25D, dy = w.rand.nextFloat() * f + 0.25D, dz = w.rand.nextFloat() * f + 0.25D;
        EntityItem e = new EntityItem(w, pos.getX() + dx, pos.getY() + dy, pos.getZ() + dz, stack);
        e.setDefaultPickupDelay();
        w.spawnEntity(e);
    }
    private static boolean captureDropsFor(World w, BlockPos pos, ItemStack stack) { return false; }
    protected void dropXpOnBlockBreak(World w, BlockPos pos, int amount) {
        if (w.isRemote || !w.getGameRules().getBoolean("doTileDrops")) return;
        while (amount > 0) {
            int k = EntityXPOrb.getXPSplit(amount);
            amount -= k;
            w.spawnEntity(new EntityXPOrb(w, pos.getX() + 0.5D, pos.getY() + 0.5D, pos.getZ() + 0.5D, k));
        }
    }
    public int damageDropped(IBlockState s) { return 0; }
    @Deprecated public float getExplosionResistance(Entity e) { return blockResistance / 5.0F; }
    @Deprecated @Nullable public RayTraceResult collisionRayTrace(IBlockState s, World w, BlockPos pos, Vec3d start, Vec3d end) { return rayTrace(pos, start, end, s.getBoundingBox(w, pos)); }
    @Nullable protected RayTraceResult rayTrace(BlockPos pos, Vec3d start, Vec3d end, AxisAlignedBB box) {
        Vec3d a = start.subtract(pos.getX(), pos.getY(), pos.getZ()), b = end.subtract(pos.getX(), pos.getY(), pos.getZ());
        RayTraceResult r = box.calculateIntercept(a, b);
        return r == null ? null : new RayTraceResult(r.hitVec.add(pos.getX(), pos.getY(), pos.getZ()), r.sideHit, pos);
    }
    public void onExplosionDestroy(World w, BlockPos pos, Explosion e) {}
    public BlockRenderLayer getRenderLayer() { return sc_vanilla ? BlockRenderLayer.values()[Native.blockQuery(sc_id << 16, Native.Q_LAYER)] : BlockRenderLayer.SOLID; }
    public boolean canPlaceBlockOnSide(World w, BlockPos pos, EnumFacing side) { return canPlaceBlockAt(w, pos); }
    public boolean canPlaceBlockAt(World w, BlockPos pos) { return w.getBlockState(pos).getBlock().isReplaceable(w, pos); }
    public boolean onBlockActivated(World w, BlockPos pos, IBlockState s, EntityPlayer p, EnumHand hand, EnumFacing side, float hx, float hy, float hz) { return false; }
    public void onEntityWalk(World w, BlockPos pos, Entity e) {}
    @Deprecated public IBlockState getStateForPlacement(World w, BlockPos pos, EnumFacing side, float hx, float hy, float hz, int meta, EntityLivingBase placer) { return getStateFromMeta(meta); }
    public void onBlockClicked(World w, BlockPos pos, EntityPlayer p) {}
    public Vec3d modifyAcceleration(World w, BlockPos pos, Entity e, Vec3d motion) { return motion; }
    @Deprecated public int getWeakPower(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing side) { return 0; }
    @Deprecated public boolean canProvidePower(IBlockState s) { return sc_vanilla && sc_q(s, Native.Q_PROVIDES_POWER) != 0; }
    public void onEntityCollision(World w, BlockPos pos, IBlockState s, Entity e) {}
    @Deprecated public int getStrongPower(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing side) { return 0; }
    public void harvestBlock(World w, EntityPlayer p, BlockPos pos, IBlockState s, @Nullable TileEntity te, ItemStack tool) {
        p.addStat(StatList.getBlockStats(this));
        p.addExhaustion(0.005F);
        if (canSilkHarvest(w, pos, s, p) && EnchantmentHelper.getEnchantmentLevel(Enchantments.SILK_TOUCH, tool) > 0) {
            NonNullList<ItemStack> items = NonNullList.create();
            ItemStack silk = getSilkTouchDrop(s);
            if (!silk.isEmpty()) items.add(silk);
            net.minecraftforge.event.ForgeEventFactory.fireBlockHarvesting(items, w, pos, s, 0, 1.0F, true, p);
            for (ItemStack i : items) spawnAsEntity(w, pos, i);
        } else {
            harvesters.set(p);
            dropBlockAsItem(w, pos, s, EnchantmentHelper.getEnchantmentLevel(Enchantments.FORTUNE, tool));
            harvesters.set(null);
        }
    }
    @Deprecated protected boolean canSilkHarvest() { return getDefaultState().isFullCube() && !hasTileEntity(getDefaultState()); }
    protected ItemStack getSilkTouchDrop(IBlockState s) {
        Item item = Item.getItemFromBlock(this);
        int meta = 0;
        if (item.getHasSubtypes()) meta = getMetaFromState(s);
        return new ItemStack(item, 1, meta);
    }
    public int quantityDroppedWithBonus(int fortune, Random r) { return quantityDropped(r); }
    public void onBlockPlacedBy(World w, BlockPos pos, IBlockState s, EntityLivingBase placer, ItemStack stack) {}
    public boolean canSpawnInBlock() { return !material.isSolid() && !material.isLiquid(); }
    public Block setTranslationKey(String key) { translationKey = key; return this; }
    public String getLocalizedName() { return I18n.translateToLocal(getTranslationKey() + ".name"); }
    public String getTranslationKey() { return "tile." + translationKey; }
    @Deprecated public boolean eventReceived(IBlockState s, World w, BlockPos pos, int id, int param) { return false; }
    public boolean getEnableStats() { return enableStats; }
    protected Block disableStats() { enableStats = false; return this; }
    @Deprecated public EnumPushReaction getPushReaction(IBlockState s) { return material.getPushReaction(); }
    @Deprecated public float getAmbientOcclusionLightValue(IBlockState s) { return s.isBlockNormalCube() ? 0.2F : 1.0F; }
    public void onFallenUpon(World w, BlockPos pos, Entity e, float dist) { e.fall(dist, 1.0F); }
    public void onLanded(World w, Entity e) { e.motionY = 0.0D; }
    @Deprecated public ItemStack getItem(World w, BlockPos pos, IBlockState s) { return new ItemStack(Item.getItemFromBlock(this), 1, damageDropped(s)); }
    public void getSubBlocks(CreativeTabs tab, NonNullList<ItemStack> items) { items.add(new ItemStack(this)); }
    public CreativeTabs getCreativeTab() { return displayOnCreativeTab; }
    public Block setCreativeTab(CreativeTabs tab) { displayOnCreativeTab = tab; return this; }
    public void onBlockHarvested(World w, BlockPos pos, IBlockState s, EntityPlayer p) {}
    public void fillWithRain(World w, BlockPos pos) {}
    public boolean requiresUpdates() { return true; }
    public boolean canDropFromExplosion(Explosion e) { return true; }
    public boolean isAssociatedBlock(Block other) { return this == other; }
    public static boolean isEqualTo(Block a, Block b) { return a != null && b != null && (a == b || a.isAssociatedBlock(b)); }
    @Deprecated public boolean hasComparatorInputOverride(IBlockState s) { return false; }
    @Deprecated public int getComparatorInputOverride(IBlockState s, World w, BlockPos pos) { return 0; }
    protected BlockStateContainer createBlockState() { return new BlockStateContainer(this); }
    public BlockStateContainer getBlockState() { return blockState; }
    protected final void setDefaultState(IBlockState s) { if (!sc_vanilla) defaultBlockState = s; }
    public final IBlockState getDefaultState() { return defaultBlockState; }
    public EnumOffsetType getOffsetType() { return EnumOffsetType.NONE; }
    @Deprecated public Vec3d getOffset(IBlockState s, IBlockAccess w, BlockPos pos) {
        EnumOffsetType t = getOffsetType();
        if (t == EnumOffsetType.NONE) return Vec3d.ZERO;
        long l = MathHelper.getCoordinateRandom(pos.getX(), 0, pos.getZ());
        return new Vec3d(((double) ((float) (l >> 16 & 15L) / 15.0F) - 0.5D) * 0.5D, t == EnumOffsetType.XYZ ? ((double) ((float) (l >> 20 & 15L) / 15.0F) - 1.0D) * 0.2D : 0.0D, ((double) ((float) (l >> 24 & 15L) / 15.0F) - 0.5D) * 0.5D);
    }
    @Deprecated public SoundType getSoundType() { return blockSoundType; }
    public String toString() { return "Block{" + REGISTRY.getNameForObject(this) + "}"; }
    public void addInformation(ItemStack stack, @Nullable World w, List<String> tooltip, ITooltipFlag flag) {}

    public enum EnumOffsetType { NONE, XZ, XYZ }

    /* =================================================================== Forge additions */
    public float getSlipperiness(IBlockState s, IBlockAccess w, BlockPos pos, @Nullable Entity e) { return slipperiness; }
    public void setDefaultSlipperiness(float v) { slipperiness = v; }
    public int getLightValue(IBlockState s, IBlockAccess w, BlockPos pos) {
        if (s.getBlock() != this) return s.getLightValue(w, pos);
        return s.getLightValue();
    }
    public boolean isLadder(IBlockState s, IBlockAccess w, BlockPos pos, EntityLivingBase e) { return sc_vanilla && (this == Blocks.LADDER || this == Blocks.VINE); }
    public boolean isNormalCube(IBlockState s, IBlockAccess w, BlockPos pos) { return s.isNormalCube(); }
    public boolean doesSideBlockChestOpening(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing side) { return s.isSideSolid(w, pos, side); }
    @Deprecated public boolean isSideSolid(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing side) {
        if (s.isTopSolid() && side == EnumFacing.UP) return true;
        return s.getBlockFaceShape(w, pos, side) == BlockFaceShape.SOLID;
    }
    public boolean isBurning(IBlockAccess w, BlockPos pos) { return false; }
    public boolean isAir(IBlockState s, IBlockAccess w, BlockPos pos) { return s.getMaterial() == Material.AIR; }
    public boolean canHarvestBlock(IBlockAccess w, BlockPos pos, EntityPlayer p) { return net.minecraftforge.common.ForgeHooks.canHarvestBlock(this, p, w, pos); }
    public boolean removedByPlayer(IBlockState s, World w, BlockPos pos, EntityPlayer p, boolean willHarvest) {
        onBlockHarvested(w, pos, s, p);
        return w.setBlockState(pos, Blocks.AIR.getDefaultState(), w.isRemote ? 11 : 3);
    }
    public int getFlammability(IBlockAccess w, BlockPos pos, EnumFacing face) { return Native.fireInfo(sc_id, 1); }
    public boolean isFlammable(IBlockAccess w, BlockPos pos, EnumFacing face) { return getFlammability(w, pos, face) > 0; }
    public int getFireSpreadSpeed(IBlockAccess w, BlockPos pos, EnumFacing face) { return Native.fireInfo(sc_id, 0); }
    public boolean isFireSource(World w, BlockPos pos, EnumFacing side) {
        if (side != EnumFacing.UP) return false;
        if (this == Blocks.NETHERRACK || this == Blocks.MAGMA) return true;
        return w.provider.getDimension() == 1 && this == Blocks.BEDROCK;
    }
    public boolean hasTileEntity(IBlockState s) { return this instanceof ITileEntityProvider || hasTileEntity; }
    @Nullable public TileEntity createTileEntity(World w, IBlockState s) {
        if (this instanceof ITileEntityProvider) return ((ITileEntityProvider) this).createNewTileEntity(w, getMetaFromState(s));
        return null;
    }
    public int quantityDropped(IBlockState s, int fortune, Random r) { return quantityDroppedWithBonus(fortune, r); }
    @Deprecated public List<ItemStack> getDrops(IBlockAccess w, BlockPos pos, IBlockState s, int fortune) {
        NonNullList<ItemStack> ret = NonNullList.create();
        getDrops(ret, w, pos, s, fortune);
        return ret;
    }
    public void getDrops(NonNullList<ItemStack> drops, IBlockAccess w, BlockPos pos, IBlockState s, int fortune) {
        Random rand = w instanceof World ? ((World) w).rand : RANDOM;
        int count = quantityDropped(s, fortune, rand);
        for (int i = 0; i < count; i++) {
            Item item = getItemDropped(s, rand, fortune);
            if (item != Items.AIR) drops.add(new ItemStack(item, 1, damageDropped(s)));
        }
    }
    public boolean canSilkHarvest(World w, BlockPos pos, IBlockState s, EntityPlayer p) { return canSilkHarvest(); }
    public boolean canCreatureSpawn(IBlockState s, IBlockAccess w, BlockPos pos, EntityLiving.SpawnPlacementType type) { return isSideSolid(s, w, pos, EnumFacing.UP); }
    public boolean isBed(IBlockState s, IBlockAccess w, BlockPos pos, @Nullable Entity player) { return this == Blocks.BED; }
    @Nullable public BlockPos getBedSpawnPosition(IBlockState s, IBlockAccess w, BlockPos pos, @Nullable EntityPlayer p) { return null; }
    public void setBedOccupied(IBlockAccess w, BlockPos pos, EntityPlayer p, boolean occupied) {}
    public EnumFacing getBedDirection(IBlockState s, IBlockAccess w, BlockPos pos) { return s.getValue(BlockHorizontal.FACING); }
    public boolean isBedFoot(IBlockAccess w, BlockPos pos) { return false; }
    public void beginLeavesDecay(IBlockState s, World w, BlockPos pos) {}
    public boolean canSustainLeaves(IBlockState s, IBlockAccess w, BlockPos pos) { return false; }
    public boolean isLeaves(IBlockState s, IBlockAccess w, BlockPos pos) { return s.getMaterial() == Material.LEAVES; }
    public boolean canBeReplacedByLeaves(IBlockState s, IBlockAccess w, BlockPos pos) { return isAir(s, w, pos) || isLeaves(s, w, pos); }
    public boolean isWood(IBlockAccess w, BlockPos pos) { return false; }
    public boolean isReplaceableOreGen(IBlockState s, IBlockAccess w, BlockPos pos, Predicate<IBlockState> target) { return target.apply(s); }
    public float getExplosionResistance(World w, BlockPos pos, @Nullable Entity e, Explosion ex) { return getExplosionResistance(e); }
    public void onBlockExploded(World w, BlockPos pos, Explosion ex) { w.setBlockToAir(pos); onExplosionDestroy(w, pos, ex); }
    public boolean canConnectRedstone(IBlockState s, IBlockAccess w, BlockPos pos, @Nullable EnumFacing side) { return s.canProvidePower() && side != null; }
    public boolean canPlaceTorchOnTop(IBlockState s, IBlockAccess w, BlockPos pos) {
        if (s.isTopSolid() || s.getBlockFaceShape(w, pos, EnumFacing.UP) == BlockFaceShape.SOLID) return this != Blocks.END_GATEWAY && this != Blocks.LIT_PUMPKIN;
        return this instanceof BlockFence || this == Blocks.GLASS || this == Blocks.COBBLESTONE_WALL || this == Blocks.STAINED_GLASS;
    }
    public ItemStack getPickBlock(IBlockState s, RayTraceResult target, World w, BlockPos pos, EntityPlayer p) { return getItem(w, pos, s); }
    public boolean isFoliage(IBlockAccess w, BlockPos pos) { return false; }
    public boolean addLandingEffects(IBlockState s, WorldServer w, BlockPos pos, IBlockState iblockstate, EntityLivingBase e, int n) { return false; }
    public boolean addRunningEffects(IBlockState s, World w, BlockPos pos, Entity e) { return false; }
    public boolean addHitEffects(IBlockState s, World w, RayTraceResult target, ParticleManager m) { return false; }
    public boolean addDestroyEffects(World w, BlockPos pos, ParticleManager m) { return false; }
    public boolean canSustainPlant(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing dir, IPlantable plantable) {
        IBlockState plant = plantable.getPlant(w, pos.offset(dir));
        EnumPlantType type = plantable.getPlantType(w, pos.offset(dir));
        if (plant.getBlock() == Blocks.CACTUS) return this == Blocks.CACTUS || this == Blocks.SAND;
        if (plant.getBlock() == Blocks.REEDS && this == Blocks.REEDS) return true;
        switch (type) {
            case Desert: return this == Blocks.SAND || this == Blocks.HARDENED_CLAY || this == Blocks.STAINED_HARDENED_CLAY;
            case Nether: return this == Blocks.SOUL_SAND;
            case Crop: return this == Blocks.FARMLAND;
            case Cave: return s.isSideSolid(w, pos, EnumFacing.UP);
            case Plains: return this == Blocks.GRASS || this == Blocks.DIRT || this == Blocks.FARMLAND;
            case Water: return s.getMaterial() == Material.WATER && s.getValue(BlockLiquid.LEVEL) == 0;
            case Beach:
                boolean ground = this == Blocks.GRASS || this == Blocks.DIRT || this == Blocks.SAND;
                boolean water = w.getBlockState(pos.east()).getMaterial() == Material.WATER || w.getBlockState(pos.west()).getMaterial() == Material.WATER
                    || w.getBlockState(pos.north()).getMaterial() == Material.WATER || w.getBlockState(pos.south()).getMaterial() == Material.WATER;
                return ground && water;
        }
        return false;
    }
    public void onPlantGrow(IBlockState s, World w, BlockPos pos, BlockPos source) {
        if (this == Blocks.GRASS || this == Blocks.FARMLAND) w.setBlockState(pos, Blocks.DIRT.getDefaultState(), 2);
    }
    public boolean isFertile(World w, BlockPos pos) { return this == Blocks.FARMLAND && w.getBlockState(pos).getValue(BlockFarmland.MOISTURE) > 0; }
    public int getLightOpacity(IBlockState s, IBlockAccess w, BlockPos pos) { return s.getLightOpacity(); }
    public boolean canEntityDestroy(IBlockState s, IBlockAccess w, BlockPos pos, Entity e) {
        if (e instanceof net.minecraft.entity.boss.EntityDragon) return this != Blocks.BARRIER && this != Blocks.OBSIDIAN && this != Blocks.END_STONE && this != Blocks.BEDROCK && this != Blocks.END_PORTAL && this != Blocks.END_PORTAL_FRAME && this != Blocks.COMMAND_BLOCK && this != Blocks.REPEATING_COMMAND_BLOCK && this != Blocks.CHAIN_COMMAND_BLOCK && this != Blocks.IRON_BARS && this != Blocks.END_GATEWAY;
        return true;
    }
    public boolean isBeaconBase(IBlockAccess w, BlockPos pos, BlockPos beacon) { return this == Blocks.EMERALD_BLOCK || this == Blocks.GOLD_BLOCK || this == Blocks.DIAMOND_BLOCK || this == Blocks.IRON_BLOCK; }
    public boolean rotateBlock(World w, BlockPos pos, EnumFacing axis) {
        IBlockState s = w.getBlockState(pos);
        for (IProperty<?> p : s.getProperties().keySet()) {
            if ((p.getName().equals("facing") || p.getName().equals("rotation")) && p.getValueClass() == EnumFacing.class) {
                @SuppressWarnings("unchecked") IProperty<EnumFacing> fp = (IProperty<EnumFacing>) p;
                EnumFacing f = s.getValue(fp).rotateAround(axis.getAxis());
                if (fp.getAllowedValues().contains(f)) { w.setBlockState(pos, s.withProperty(fp, f)); return true; }
            }
        }
        return false;
    }
    @Nullable public EnumFacing[] getValidRotations(World w, BlockPos pos) { return null; }
    public float getEnchantPowerBonus(World w, BlockPos pos) { return this == Blocks.BOOKSHELF ? 1 : 0; }
    public boolean recolorBlock(World w, BlockPos pos, EnumFacing side, EnumDyeColor color) { return false; }
    public int getExpDrop(IBlockState s, IBlockAccess w, BlockPos pos, int fortune) { return 0; }
    public void onNeighborChange(IBlockAccess w, BlockPos pos, BlockPos neighbor) {}
    public void observedNeighborChange(IBlockState s, World w, BlockPos pos, Block changed, BlockPos changedPos) {}
    public boolean shouldCheckWeakPower(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing side) { return s.isNormalCube(); }
    public boolean getWeakChanges(IBlockAccess w, BlockPos pos) { return false; }
    public void setHarvestLevel(String tool, int level) { for (IBlockState s : getBlockState().getValidStates()) setHarvestLevel(tool, level, s); }
    public void setHarvestLevel(String tool, int level, IBlockState s) { int idx = getMetaFromState(s) & 15; harvestTool[idx] = tool; harvestLevel[idx] = level; }
    @Nullable public String getHarvestTool(IBlockState s) { return harvestTool[getMetaFromState(s) & 15]; }
    public int getHarvestLevel(IBlockState s) { String t = harvestTool[getMetaFromState(s) & 15]; return t == null ? -1 : harvestLevel[getMetaFromState(s) & 15]; }
    public boolean isToolEffective(String type, IBlockState s) {
        if ("pickaxe".equals(type) && (this == Blocks.REDSTONE_ORE || this == Blocks.LIT_REDSTONE_ORE || this == Blocks.OBSIDIAN)) return false;
        return type != null && type.equals(getHarvestTool(s));
    }
    public IBlockState getExtendedState(IBlockState s, IBlockAccess w, BlockPos pos) { return s; }
    public boolean canRenderInLayer(IBlockState s, BlockRenderLayer layer) { return getRenderLayer() == layer; }
    public SoundType getSoundType(IBlockState s, World w, BlockPos pos, @Nullable Entity e) { return getSoundType(); }
    @Nullable public float[] getBeaconColorMultiplier(IBlockState s, World w, BlockPos pos, BlockPos beacon) { return null; }
    public Vec3d getFogColor(World w, BlockPos pos, IBlockState s, Entity e, Vec3d original, float partial) { return original; }
    public IBlockState getStateAtViewpoint(IBlockState s, IBlockAccess w, BlockPos pos, Vec3d viewpoint) { return s; }
    public IBlockState getStateForPlacement(World w, BlockPos pos, EnumFacing side, float hx, float hy, float hz, int meta, EntityLivingBase placer, EnumHand hand) { return getStateForPlacement(w, pos, side, hx, hy, hz, meta, placer); }
    public boolean canBeConnectedTo(IBlockAccess w, BlockPos pos, EnumFacing side) { return false; }
    @Nullable public PathNodeType getAiPathNodeType(IBlockState s, IBlockAccess w, BlockPos pos) { return isBurning(w, pos) ? PathNodeType.DAMAGE_FIRE : null; }
    @Nullable public PathNodeType getAiPathNodeType(IBlockState s, IBlockAccess w, BlockPos pos, @Nullable EntityLiving e) { return getAiPathNodeType(s, w, pos); }
    public boolean doesSideBlockRendering(IBlockState s, IBlockAccess w, BlockPos pos, EnumFacing face) { return s.isOpaqueCube(); }
    public boolean isStickyBlock(IBlockState s) { return this == Blocks.SLIME_BLOCK; }
    @Nullable public Boolean isEntityInsideMaterial(IBlockAccess w, BlockPos pos, IBlockState s, Entity e, double yToTest, Material m, boolean testingHead) { return null; }
    @Nullable public Boolean isAABBInsideMaterial(World w, BlockPos pos, AxisAlignedBB box, Material m) { return null; }
    @Nullable public Boolean isAABBInsideLiquid(World w, BlockPos pos, AxisAlignedBB box) { return null; }
    public boolean canDropFromExplosion() { return true; }
    public boolean isToolEffective(String type) { return false; }
}
