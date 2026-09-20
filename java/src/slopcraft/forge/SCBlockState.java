/* SCBlockState - the IBlockState implementation (vanilla's BlockStateContainer.StateImplementation), written from
 * scratch. index is the position in the Java state list (properties sorted by name, last fastest, values in their
 * allowed-values order); cIndex is the engine's state index for the same state (the engine orders values its own
 * way, e.g. booleans false-first), so the engine BState is (block id << 16) | cIndex. */
package slopcraft.forge;

import java.util.*;
import com.google.common.collect.ImmutableList;
import com.google.common.collect.ImmutableMap;
import net.minecraft.block.Block;
import net.minecraft.block.material.*;
import net.minecraft.block.properties.IProperty;
import net.minecraft.block.properties.PropertyHelper;
import net.minecraft.block.state.*;
import net.minecraft.entity.Entity;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.util.*;
import net.minecraft.util.math.*;
import net.minecraft.world.IBlockAccess;
import net.minecraft.world.World;

public class SCBlockState extends BlockStateBase {
    protected final Block block;
    private final BlockStateContainer container;
    public final int index;
    public int cIndex = -1;
    private List<IBlockState> all;
    private ImmutableMap<IProperty<?>, Comparable<?>> props;

    protected SCBlockState(Block block, BlockStateContainer container, int index) { this.block = block; this.container = container; this.index = index; }

    public void sc_link(List<IBlockState> states) { all = states; }

    /* engine BState for this state (block must be registered with the engine) */
    public int sc_id() { return (block.sc_id << 16) | (cIndex < 0 ? 0 : cIndex); }

    private int valueIndex(IProperty<?> p) {
        IProperty<?>[] ps = container.sc_props;
        for (int i = 0; i < ps.length; i++) if (ps[i] == p || ps[i].equals(p)) return (index / container.sc_strides[i]) % ps[i].getAllowedValues().size();
        return -1;
    }
    private int slot(IProperty<?> p) {
        IProperty<?>[] ps = container.sc_props;
        for (int i = 0; i < ps.length; i++) if (ps[i] == p) return i;
        for (int i = 0; i < ps.length; i++) if (ps[i].equals(p)) return i;
        return -1;
    }

    public Collection<IProperty<?>> getPropertyKeys() { return Collections.unmodifiableList(Arrays.asList(container.sc_props)); }

    @SuppressWarnings("unchecked")
    public <T extends Comparable<T>> T getValue(IProperty<T> p) {
        int s = slot(p);
        if (s < 0) throw new IllegalArgumentException("Cannot get property " + p + " as it does not exist in " + container);
        IProperty<?> own = container.sc_props[s];
        int vi = (index / container.sc_strides[s]) % own.getAllowedValues().size();
        return (T) nth(own.getAllowedValues(), vi);
    }

    private static Object nth(Collection<?> c, int i) {
        if (c instanceof List) return ((List<?>) c).get(i);
        int k = 0;
        for (Object o : c) if (k++ == i) return o;
        throw new IndexOutOfBoundsException();
    }

    public <T extends Comparable<T>, V extends T> IBlockState withProperty(IProperty<T> p, V value) {
        int s = slot(p);
        if (s < 0) throw new IllegalArgumentException("Cannot set property " + p + " as it does not exist in " + container);
        IProperty<?> own = container.sc_props[s];
        int vi = 0, found = -1;
        for (Object o : own.getAllowedValues()) { if (o.equals(value)) { found = vi; break; } vi++; }
        if (found < 0) throw new IllegalArgumentException("Cannot set property " + p + " to " + value + " on block " + Block.REGISTRY.getNameForObject(block) + ", it is not an allowed value");
        int cur = (index / container.sc_strides[s]) % own.getAllowedValues().size();
        return all.get(index + (found - cur) * container.sc_strides[s]);
    }

    public ImmutableMap<IProperty<?>, Comparable<?>> getProperties() {
        if (props == null) {
            ImmutableMap.Builder<IProperty<?>, Comparable<?>> b = ImmutableMap.builder();
            for (IProperty<?> p : container.sc_props) b.put(p, (Comparable<?>) nth(p.getAllowedValues(), valueIndex(p)));
            props = b.build();
        }
        return props;
    }
    public Block getBlock() { return block; }
    public BlockStateContainer sc_container() { return container; }
    public List<IBlockState> sc_all() { return all; }

    /* ---- helpers used by NBTUtil / model code ---- */
    @SuppressWarnings({"unchecked", "rawtypes"})
    public static String valueName(IBlockState s, IProperty<?> p) { return ((IProperty) p).getName((Comparable) s.getValue((IProperty) p)); }
    @SuppressWarnings({"unchecked", "rawtypes"})
    public static IBlockState withValueName(IBlockState s, String prop, String value) {
        for (IProperty<?> p : s.getPropertyKeys()) {
            if (!p.getName().equals(prop)) continue;
            com.google.common.base.Optional<?> v = p.parseValue(value);
            if (v.isPresent()) return s.withProperty((IProperty) p, (Comparable) v.get());
        }
        return s;
    }
    /* the engine value index of p's value in this state (the property must be bound: sc_cNames set) */
    @SuppressWarnings({"unchecked", "rawtypes"})
    public int sc_cValue(IProperty<?> p) {
        String name = ((IProperty) p).getName((Comparable) getValue((IProperty) p));
        String[] c = p instanceof PropertyHelper ? ((PropertyHelper<?>) p).sc_cNames : null;
        if (c == null) return valueIndex(p);
        for (int i = 0; i < c.length; i++) if (c[i].equals(name)) return i;
        return 0;
    }

    /* ---- IBlockBehaviors / IBlockProperties: forward to the block like vanilla ---- */
    public boolean onBlockEventReceived(World w, BlockPos pos, int id, int param) { return block.eventReceived(this, w, pos, id, param); }
    public void neighborChanged(World w, BlockPos pos, Block from, BlockPos fromPos) { block.neighborChanged(this, w, pos, from, fromPos); }
    public Material getMaterial() { return block.getMaterial(this); }
    public boolean isFullBlock() { return block.isFullBlock(this); }
    public boolean canEntitySpawn(Entity e) { return block.canEntitySpawn(this, e); }
    public int getLightOpacity() { return block.getLightOpacity(this); }
    public int getLightOpacity(IBlockAccess w, BlockPos pos) { return block.getLightOpacity(this, w, pos); }
    public int getLightValue() { return block.getLightValue(this); }
    public int getLightValue(IBlockAccess w, BlockPos pos) { return block.getLightValue(this, w, pos); }
    public boolean isTranslucent() { return block.isTranslucent(this); }
    public boolean useNeighborBrightness() { return block.getUseNeighborBrightness(this); }
    public MapColor getMapColor(IBlockAccess w, BlockPos pos) { return block.getMapColor(this, w, pos); }
    public IBlockState withRotation(Rotation r) { return block.withRotation(this, r); }
    public IBlockState withMirror(Mirror m) { return block.withMirror(this, m); }
    public boolean isFullCube() { return block.isFullCube(this); }
    public boolean hasCustomBreakingProgress() { return block.hasCustomBreakingProgress(this); }
    public EnumBlockRenderType getRenderType() { return block.getRenderType(this); }
    public int getPackedLightmapCoords(IBlockAccess w, BlockPos pos) { return block.getPackedLightmapCoords(this, w, pos); }
    public float getAmbientOcclusionLightValue() { return block.getAmbientOcclusionLightValue(this); }
    public boolean isBlockNormalCube() { return block.isBlockNormalCube(this); }
    public boolean isNormalCube() { return block.isNormalCube(this); }
    public boolean canProvidePower() { return block.canProvidePower(this); }
    public int getWeakPower(IBlockAccess w, BlockPos pos, EnumFacing side) { return block.getWeakPower(this, w, pos, side); }
    public boolean hasComparatorInputOverride() { return block.hasComparatorInputOverride(this); }
    public int getComparatorInputOverride(World w, BlockPos pos) { return block.getComparatorInputOverride(this, w, pos); }
    public float getBlockHardness(World w, BlockPos pos) { return block.getBlockHardness(this, w, pos); }
    public float getPlayerRelativeBlockHardness(EntityPlayer p, World w, BlockPos pos) { return block.getPlayerRelativeBlockHardness(this, p, w, pos); }
    public int getStrongPower(IBlockAccess w, BlockPos pos, EnumFacing side) { return block.getStrongPower(this, w, pos, side); }
    public EnumPushReaction getPushReaction() { return block.getPushReaction(this); }
    public IBlockState getActualState(IBlockAccess w, BlockPos pos) { return block.getActualState(this, w, pos); }
    public AxisAlignedBB getSelectedBoundingBox(World w, BlockPos pos) { return block.getSelectedBoundingBox(this, w, pos); }
    public boolean shouldSideBeRendered(IBlockAccess w, BlockPos pos, EnumFacing side) { return block.shouldSideBeRendered(this, w, pos, side); }
    public boolean isOpaqueCube() { return block.isOpaqueCube(this); }
    public AxisAlignedBB getCollisionBoundingBox(IBlockAccess w, BlockPos pos) { return block.getCollisionBoundingBox(this, w, pos); }
    public void addCollisionBoxToList(World w, BlockPos pos, AxisAlignedBB mask, List<AxisAlignedBB> list, Entity e, boolean actual) { block.addCollisionBoxToList(this, w, pos, mask, list, e, actual); }
    public AxisAlignedBB getBoundingBox(IBlockAccess w, BlockPos pos) { return block.getBoundingBox(this, w, pos); }
    public RayTraceResult collisionRayTrace(World w, BlockPos pos, Vec3d a, Vec3d b) { return block.collisionRayTrace(this, w, pos, a, b); }
    public boolean isTopSolid() { return block.isTopSolid(this); }
    public boolean doesSideBlockRendering(IBlockAccess w, BlockPos pos, EnumFacing side) { return block.doesSideBlockRendering(this, w, pos, side); }
    public boolean isSideSolid(IBlockAccess w, BlockPos pos, EnumFacing side) { return block.isSideSolid(this, w, pos, side); }
    public boolean doesSideBlockChestOpening(IBlockAccess w, BlockPos pos, EnumFacing side) { return block.doesSideBlockChestOpening(this, w, pos, side); }
    public Vec3d getOffset(IBlockAccess w, BlockPos pos) { return block.getOffset(this, w, pos); }
    public boolean causesSuffocation() { return block.causesSuffocation(this); }
    public BlockFaceShape getBlockFaceShape(IBlockAccess w, BlockPos pos, EnumFacing side) { return block.getBlockFaceShape(w, this, pos, side); }
}
