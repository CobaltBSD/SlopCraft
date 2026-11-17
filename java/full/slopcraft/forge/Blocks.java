/* Blocks - a Forge block's own behaviour, as the engine's mod block class asks for it (src/mods.h ModBlockHooks,
 * src/forge/forge_ext.c).
 *
 * The engine runs every block, a Forge mod's included, and asks the mod only where the mod's class overrides one
 * of Block's methods: which ones is worked out once per block here (callbacks) and handed over with the block, so
 * a block that overrides nothing is never called. When the engine does call, it is Block's own method on the
 * mod's object, with the World view of the world it happened in - onBlockActivated opening a machine's screen,
 * neighborChanged recomputing a cable, updateTick running a scheduled update - exactly as vanilla's World does.
 *
 * Also the other half of a Forge block's states (the engine's is src/mods.c): a block whose getStateFromMeta gives
 * more than one state keeps its metadata in the world as a property of sixteen values, and getStateFromMeta /
 * getMetaFromState, the mod's own, remain the mapping between that number and the mod's properties. */
package slopcraft.forge;

import java.lang.reflect.Method;
import java.util.HashSet;
import java.util.Random;
import java.util.Set;

import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.EnumHand;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.IBlockAccess;
import net.minecraft.world.World;

public final class Blocks {
    private Blocks() {}

    static volatile boolean wired;

    // src/mods.h MOD_BCB_*
    static final int PLACEMENT = 1, PLACED_BY = 2, ACTIVATED = 4, CLICKED = 8, NEIGHBOR = 16, TICK = 32, RANDOM = 64,
                     DISPLAY = 128, COLLIDE = 256, WALK = 512, ADDED = 1024, BROKEN = 2048, POWER = 4096, GROWABLE = 8192;
    // the engine's calls (forge_ext.c)
    static final int C_PLACEMENT = 0, C_PLACED_BY = 1, C_ACTIVATED = 2, C_CLICKED = 3, C_NEIGHBOR = 4, C_TICK = 5,
                     C_RANDOM = 6, C_DISPLAY = 7, C_COLLIDE = 8, C_WALK = 9, C_ADDED = 10, C_BROKEN = 11, C_WEAK = 12,
                     C_STRONG = 13, C_GROW = 14;

    private static final Random RANDOM_SOURCE = new Random();
    private static final boolean TRACE = Boolean.getBoolean("slopcraft.forge.traceBlocks");
    private static final Set<String> FAILED = new HashSet<>();

    /** Does b's class (or a class between it and Block) override this method of Block's? The mod's classes carry
     *  SRG names at run time and the layer's the same after reobfuscation, so both spellings are tried. */
    private static boolean overrides(Block b, String srg, String mcp, Class<?>... params) {
        for (String n : new String[] {srg, mcp}) {
            try {
                Method m = b.getClass().getMethod(n, params);
                return m.getDeclaringClass() != Block.class;
            } catch (NoSuchMethodException ignored) {
                // the other name
            }
        }
        return false;
    }

    /** the MOD_BCB_* bits of the behaviours b's class has of its own */
    static int callbacks(Block b) {
        int m = callbacks0(b);
        if (TRACE) Host.log(0, "blocks: " + b.getRegistryName() + " overrides 0x" + Integer.toHexString(m));
        return m;
    }

    private static int callbacks0(Block b) {
        int m = 0;
        if (overrides(b, "func_180642_a", "getStateForPlacement", World.class, BlockPos.class, EnumFacing.class, float.class, float.class, float.class, int.class, EntityLivingBase.class)
            || overrides(b, "getStateForPlacement", "getStateForPlacement", World.class, BlockPos.class, EnumFacing.class, float.class, float.class, float.class, int.class, EntityLivingBase.class, EnumHand.class))
            m |= PLACEMENT;
        if (overrides(b, "func_180633_a", "onBlockPlacedBy", World.class, BlockPos.class, IBlockState.class, EntityLivingBase.class, ItemStack.class)) m |= PLACED_BY;
        if (overrides(b, "func_180639_a", "onBlockActivated", World.class, BlockPos.class, IBlockState.class, EntityPlayer.class, EnumHand.class, EnumFacing.class, float.class, float.class, float.class)) m |= ACTIVATED;
        if (overrides(b, "func_180649_a", "onBlockClicked", World.class, BlockPos.class, EntityPlayer.class)) m |= CLICKED;
        if (overrides(b, "func_189540_a", "neighborChanged", IBlockState.class, World.class, BlockPos.class, Block.class, BlockPos.class)) m |= NEIGHBOR;
        if (overrides(b, "func_180650_b", "updateTick", World.class, BlockPos.class, IBlockState.class, Random.class)) m |= TICK;
        boolean randomly;
        try { randomly = b.getTickRandomly(); } catch (Throwable t) { randomly = false; }
        if (randomly && (overrides(b, "func_180645_a", "randomTick", World.class, BlockPos.class, IBlockState.class, Random.class) || (m & TICK) != 0))
            m |= RANDOM;
        if (overrides(b, "func_180655_c", "randomDisplayTick", IBlockState.class, World.class, BlockPos.class, Random.class)) m |= DISPLAY;
        if (overrides(b, "func_180634_a", "onEntityCollision", World.class, BlockPos.class, IBlockState.class, Entity.class)) m |= COLLIDE;
        if (overrides(b, "func_176199_a", "onEntityWalk", World.class, BlockPos.class, Entity.class)) m |= WALK;
        if (overrides(b, "func_176213_c", "onBlockAdded", World.class, BlockPos.class, IBlockState.class)) m |= ADDED;
        if (overrides(b, "func_180663_b", "breakBlock", World.class, BlockPos.class, IBlockState.class)) m |= BROKEN;
        if (overrides(b, "func_149744_f", "canProvidePower", IBlockState.class)
            || overrides(b, "func_180656_a", "getWeakPower", IBlockState.class, IBlockAccess.class, BlockPos.class, EnumFacing.class))
            m |= POWER;
        if (b instanceof net.minecraft.block.IGrowable) m |= GROWABLE;
        return m;
    }

    /** Block.tickRate, 0 for vanilla's 10 */
    static int tickRate(Block b) {
        try { int r = b.tickRate(null); return r == 10 ? 0 : Math.max(1, r); } catch (Throwable t) { return 0; }
    }

    /** "meta=0|1|...|15" when b's metadata picks more than one state, else "" (one state, as the engine had it) */
    static String props(Block b) {
        Set<IBlockState> seen = new HashSet<>();
        for (int meta = 0; meta < 16; meta++) {
            try { seen.add(b.getStateFromMeta(meta)); } catch (Throwable t) { /* a meta the block refuses */ }
        }
        return seen.size() > 1 ? "meta=0|1|2|3|4|5|6|7|8|9|10|11|12|13|14|15" : "";
    }

    /** the engine's call: one entry for every hook, the arguments each needs (forge_ext.c block_call) */
    static int call(int what, int block, int dim, boolean remote, int x, int y, int z, int meta, int a, int b, int c,
                    int d, float hx, float hy, float hz) {
        Block blk = Block.getBlockById(block);
        if (blk == null) return -1;
        if (TRACE && what != C_DISPLAY) Host.log(0, "blocks: call " + what + " on " + blk.getRegistryName() + " meta " + meta + " at " + x + "," + y + "," + z + (remote ? " (client)" : " (server)"));
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            World w = Peers.world(dim, remote);
            BlockPos pos = new BlockPos(x, y, z);
            IBlockState s = blk.getStateFromMeta(meta);
            switch (what) {
            case C_PLACEMENT: {
                // a: the placer's entity id (-1: none)
                Entity e = a >= 0 ? Peers.view(w, a) : null;
                IBlockState r = blk.getStateForPlacement(w, pos, EnumFacing.byIndex(b), hx, hy, hz, meta,
                                                         e instanceof EntityLivingBase ? (EntityLivingBase) e : null, EnumHand.MAIN_HAND);
                return r == null || r.getBlock() != blk ? -1 : blk.getMetaFromState(r);
            }
            case C_PLACED_BY: {
                // a: the placer; b, c, d: the stack's engine item id, count and damage
                Entity e = a >= 0 ? Peers.view(w, a) : null;
                if (!(e instanceof EntityLivingBase)) return 0;
                Item it = Registrar.javaItem(b);
                ItemStack st = it == null ? ItemStack.EMPTY : new ItemStack(it, Math.max(1, c), d);
                blk.onBlockPlacedBy(w, pos, s, (EntityLivingBase) e, st);
                e.sc_push();
                return 0;
            }
            case C_ACTIVATED: {
                // a: the player, b: the hand, c: the face
                Entity e = Peers.view(w, a);
                if (!(e instanceof EntityPlayer)) return 0;
                boolean r = blk.onBlockActivated(w, pos, s, (EntityPlayer) e, b != 0 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND,
                                                 EnumFacing.byIndex(c), hx, hy, hz);
                e.sc_push();
                return r ? 1 : 0;
            }
            case C_CLICKED: {
                Entity e = Peers.view(w, a);
                if (e instanceof EntityPlayer) { blk.onBlockClicked(w, pos, (EntityPlayer) e); e.sc_push(); }
                return 0;
            }
            case C_NEIGHBOR: {
                // a: the neighbour's block id, b, c, d: its position
                Block from = Block.getBlockById(a);
                blk.neighborChanged(s, w, pos, from == null ? net.minecraft.init.Blocks.AIR : from, new BlockPos(b, c, d));
                return 0;
            }
            case C_TICK: blk.updateTick(w, pos, s, RANDOM_SOURCE); return 0;
            case C_RANDOM: blk.randomTick(w, pos, s, RANDOM_SOURCE); return 0;
            case C_DISPLAY: blk.randomDisplayTick(s, w, pos, RANDOM_SOURCE); return 0;
            case C_COLLIDE:
            case C_WALK: {
                Entity e = Peers.view(w, a);
                if (e == null) return 0;
                if (what == C_COLLIDE) blk.onEntityCollision(w, pos, s, e);
                else blk.onEntityWalk(w, pos, e);
                e.sc_push();
                return 0;
            }
            case C_ADDED: blk.onBlockAdded(w, pos, s); return 0;
            case C_BROKEN: blk.breakBlock(w, pos, s); return 0;
            case C_WEAK:
            case C_STRONG: {
                // a: the side, as vanilla passes it (the face of this block the neighbour is on, seen from there)
                if (!blk.canProvidePower(s)) return 0;
                EnumFacing side = EnumFacing.byIndex(a);
                return what == C_WEAK ? blk.getWeakPower(s, w, pos, side) : blk.getStrongPower(s, w, pos, side);
            }
            case C_GROW: {
                // ItemDye.applyBonemeal: canGrow on both sides; on the server, grow when canUseBonemeal says so
                if (!(blk instanceof net.minecraft.block.IGrowable)) return -1;
                net.minecraft.block.IGrowable g = (net.minecraft.block.IGrowable) blk;
                IBlockState at = w.getBlockState(pos);
                if (!g.canGrow(w, pos, at, w.isRemote)) return 0;
                if (!w.isRemote && g.canUseBonemeal(w, w.rand, pos, at)) g.grow(w, w.rand, pos, at);
                return 1;
            }
            default: return -1;
            }
        } catch (Throwable t) {
            String key = blk.getRegistryName() + ":" + what;
            if (FAILED.add(key)) {
                Host.log(1, "forge: " + blk.getRegistryName() + " failed in the engine's call " + what + ": " + t);
                Host.logThrowable(t);
            }
            return -1;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /* ------------------------------------------------------------------ what vanilla asks of any block's state */

    /** an empty world: what a block's state-only answers are asked against (a collision box, canCollideCheck) */
    private static final IBlockAccess EMPTY = new IBlockAccess() {
        public net.minecraft.tileentity.TileEntity getTileEntity(BlockPos pos) { return null; }
        public int getCombinedLight(BlockPos pos, int lightValue) { return 15 << 20; }
        public IBlockState getBlockState(BlockPos pos) { return net.minecraft.init.Blocks.AIR.getDefaultState(); }
        public boolean isAirBlock(BlockPos pos) { return true; }
        public net.minecraft.world.biome.Biome getBiome(BlockPos pos) { return net.minecraft.init.Biomes.PLAINS; }
        public int getStrongPower(BlockPos pos, EnumFacing direction) { return 0; }
        public net.minecraft.world.WorldType getWorldType() { return net.minecraft.world.WorldType.DEFAULT; }
        public boolean isSideSolid(BlockPos pos, EnumFacing side, boolean _default) { return _default; }
    };

    /* src/mods.h MSF_*: per metadata value */
    static final int SF_VALID = 1, SF_NO_COLLISION = 2, SF_COLLIDE = 4, SF_COLLIDE_LIQUID = 8;
    /* src/mods.h MOD_FLUID_*: what kind of fluid a block is */
    static final int FLUID_NONE = 0, FLUID_LIQUID = 1, FLUID_FORGE = 2;

    /** Pushed with a block (Registrar): its states' properties as vanilla's code asks for them - a Forge fluid's
     *  "level" is BlockLiquid.LEVEL to vanilla (IProperty.equals), so the engine reads it where vanilla's getValue
     *  would - and, per metadata value, whether it has a collision box and whether a ray hits it (canCollideCheck,
     *  without and with hitIfLiquid), and what kind of fluid it is (a BlockLiquid subclass, which vanilla draws and
     *  flows as it does water or lava, or a Forge IFluidBlock, whose code does its own). */
    static void pushExtra(Block b, int id) {
        try {
            java.util.List<net.minecraft.block.properties.IProperty<?>> props = new java.util.ArrayList<>(b.getBlockState().getProperties());
            StringBuilder ps = new StringBuilder(), vs = new StringBuilder();
            java.util.List<java.util.List<Object>> allowed = new java.util.ArrayList<>();
            for (net.minecraft.block.properties.IProperty<?> p : props) {
                if (ps.length() > 0) ps.append(';');
                ps.append(p.getName()).append('=');
                java.util.List<Object> vals = new java.util.ArrayList<>(p.getAllowedValues());
                allowed.add(vals);
                for (int i = 0; i < vals.size(); i++) {
                    if (i > 0) ps.append('|');
                    ps.append(valueName(p, vals.get(i)));
                }
            }
            int[] flags = new int[16];
            for (int meta = 0; meta < 16; meta++) {
                if (meta > 0) vs.append(';');
                IBlockState s;
                try { s = b.getStateFromMeta(meta); } catch (Throwable t) { s = null; }
                if (s == null || s.getBlock() != b) { vs.append('-'); continue; }
                int f = SF_VALID;
                try { if (s.getCollisionBoundingBox(EMPTY, BlockPos.ORIGIN) == null) f |= SF_NO_COLLISION; } catch (Throwable t) { }
                try { if (b.canCollideCheck(s, false)) f |= SF_COLLIDE; } catch (Throwable t) { f |= SF_COLLIDE; }
                try { if (b.canCollideCheck(s, true)) f |= SF_COLLIDE_LIQUID; } catch (Throwable t) { f |= SF_COLLIDE_LIQUID; }
                flags[meta] = f;
                for (int i = 0; i < props.size(); i++) {
                    if (i > 0) vs.append(',');
                    vs.append(allowed.get(i).indexOf(s.getValue(props.get(i))));
                }
            }
            int fluid = b instanceof net.minecraft.block.BlockLiquid ? FLUID_LIQUID
                      : b instanceof net.minecraftforge.fluids.IFluidBlock ? FLUID_FORGE : FLUID_NONE;
            // the layer it is drawn in, + 1 in bits 4..7: Forge's chunk builder draws a block in each layer its
            // canRenderInLayer takes (Block's own: getRenderLayer - BlockLiquid: water translucent, lava solid; an
            // ore drawn as a stone and an overlay with holes in it: CUTOUT_MIPPED), the engine in one, the most
            // see-through of them for the default state. One whose layer follows the graphics setting, as leaves'
            // does (BlockLeaves.setGraphicsLevel, which RenderGlobal sets on vanilla's two; a mod's leaves that ask
            // Blocks.LEAVES.getRenderLayer), is drawn as the engine's leaves are: bit 8
            int fancy = renderLayer(b, true), fast = renderLayer(b, false);
            int[] o = Engine.options();
            setLeavesGraphics(b, o == null || o.length < 4 || o[3] != 0);
            if (fancy >= 0) fluid |= (fancy + 1) << 4;
            if (fancy >= 0 && fast >= 0 && fancy != fast) fluid |= 1 << 8;
            // a BlockFluidBase: its getPackedLightmapCoords is the brighter of it and the block past its surface,
            // pos.down(densityDir) - bit 9, and bit 10 when that is below it (a gas: getDensity() <= 0)
            if (b instanceof net.minecraftforge.fluids.BlockFluidBase) {
                fluid |= 1 << 9;
                if (((net.minecraftforge.fluids.BlockFluidBase) b).getDensity() <= 0) fluid |= 1 << 10;
            }
            NativeBridge.blockExtra(id, ps.toString(), vs.toString(), flags, fluid);
        } catch (Throwable t) {
            Host.log(1, "forge: the states of " + b.getRegistryName() + ": " + t);
        }
    }

    /** BlockLeaves.setGraphicsLevel on vanilla's leaves (RenderGlobal.loadRenderers) and on the block if it is one */
    private static void setLeavesGraphics(Block b, boolean fancy) {
        try {
            ((net.minecraft.block.BlockLeaves) net.minecraft.init.Blocks.LEAVES).setGraphicsLevel(fancy);
            ((net.minecraft.block.BlockLeaves) net.minecraft.init.Blocks.LEAVES2).setGraphicsLevel(fancy);
            if (b instanceof net.minecraft.block.BlockLeaves) ((net.minecraft.block.BlockLeaves) b).setGraphicsLevel(fancy);
        } catch (Throwable t) { /* leaves of a shape of their own */ }
    }

    /** the most see-through BlockRenderLayer the block's default state is drawn in, with fancy or fast leaves; -1 unknown */
    private static int renderLayer(Block b, boolean fancyLeaves) {
        setLeavesGraphics(b, fancyLeaves);
        int layer = -1;
        try {
            IBlockState d = b.getDefaultState();
            for (net.minecraft.util.BlockRenderLayer l : net.minecraft.util.BlockRenderLayer.values())
                if (b.canRenderInLayer(d, l)) layer = l.ordinal();
        } catch (Throwable t) { layer = -1; }
        if (layer < 0) {
            try { layer = b.getRenderLayer().ordinal(); } catch (Throwable t) { layer = -1; }
        }
        return layer;
    }

    @SuppressWarnings({"unchecked", "rawtypes"})
    private static String valueName(net.minecraft.block.properties.IProperty p, Object v) {
        try { return p.getName((Comparable) v); } catch (Throwable t) { return String.valueOf(v); }
    }

    /** A Forge fluid, as the engine's entities ask of it: op 0 IFluidBlock.getFilledPercentage (ForgeHooks.
     *  isInsideOfMaterial), 1 Block.modifyAcceleration of a zero motion (World.handleMaterialAcceleration: its flow),
     *  2 the view from inside a BlockFluidBase (its getFogColor and getStateAtViewpoint: getFluid().getColor() and
     *  densityDir; null for any other block, whose material's fog the engine keeps). */
    static double[] fluid(int op, int block, int dim, boolean remote, int x, int y, int z) {
        Block blk = Block.getBlockById(block);
        if (blk == null) return null;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            World w = Peers.world(dim, remote);
            BlockPos pos = new BlockPos(x, y, z);
            if (op == 0) {
                if (!(blk instanceof net.minecraftforge.fluids.IFluidBlock)) return null;
                return new double[] {((net.minecraftforge.fluids.IFluidBlock) blk).getFilledPercentage(w, pos)};
            }
            if (op == 2) {
                if (!(blk instanceof net.minecraftforge.fluids.BlockFluidBase)) return null;
                net.minecraftforge.fluids.Fluid f = ((net.minecraftforge.fluids.BlockFluidBase) blk).getFluid();
                int density = net.minecraftforge.fluids.BlockFluidBase.getDensity(w, pos);
                return new double[] {f != null ? f.getColor() & 0xFFFFFF : 0xFFFFFF, density > 0 ? -1 : 1};
            }
            net.minecraft.util.math.Vec3d v = blk.modifyAcceleration(w, pos, null, new net.minecraft.util.math.Vec3d(0, 0, 0));
            return v == null ? null : new double[] {v.x, v.y, v.z};
        } catch (Throwable t) {
            String key = blk.getRegistryName() + ":fluid" + op;
            if (FAILED.add(key)) {
                Host.log(1, "forge: " + blk.getRegistryName() + " failed as a fluid (" + op + "): " + t);
                Host.logThrowable(t);
            }
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** A Java mod's fluid block as the Lua API's handler asks it (FluidBlockWrapper over its IFluidBlock; forge_ext.c
     *  bh_fluid_block): op 0 getFluid's name, 1 canDrain ("1"/"0"), 2 drain(doIt) as "name\tamount" ("" for none),
     *  3 place(new FluidStack(fluid, amount, tag), doIt) as the amount, 4 a BlockFluidBase's own density and
     *  temperature (BlockFluidBase.getDensity / getTemperature(world, pos): setDensity apart from its fluid's) as
     *  "density\ttemperature", "" for an IFluidBlock of another kind; null when the block is no IFluidBlock. A drained
     *  FluidStack's tag follows its amount (NBTTagCompound.toString). */
    static String fluidBlock(int op, int block, int dim, int x, int y, int z, String fluid, int amount, byte[] tag, boolean doIt) {
        Block blk = Block.getBlockById(block);
        if (!(blk instanceof net.minecraftforge.fluids.IFluidBlock)) return null;
        net.minecraftforge.fluids.IFluidBlock fb = (net.minecraftforge.fluids.IFluidBlock) blk;
        if (op == 4) {
            if (!(blk instanceof net.minecraftforge.fluids.BlockFluidBase)) return "";
            net.minecraftforge.fluids.BlockFluidBase bf = (net.minecraftforge.fluids.BlockFluidBase) blk;
            return bf.getDensity() + "\t" + bf.getTemperature();
        }
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            World w = Peers.world(dim, false);
            BlockPos pos = new BlockPos(x, y, z);
            switch (op) {
            case 0: return fb.getFluid() == null ? "" : fb.getFluid().getName();
            case 1: return fb.canDrain(w, pos) ? "1" : "0";
            case 2: {
                net.minecraftforge.fluids.FluidStack st = fb.drain(w, pos, doIt);
                if (st == null || st.getFluid() == null) return "";
                return st.getFluid().getName() + "\t" + st.amount + (st.tag == null ? "" : "\t" + st.tag.toString());
            }
            case 3: {
                net.minecraftforge.fluids.Fluid f = net.minecraftforge.fluids.FluidRegistry.getFluid(fluid);
                if (f == null) return "0";
                net.minecraftforge.fluids.FluidStack st = new net.minecraftforge.fluids.FluidStack(f, amount,
                        tag == null ? null : Tiles.nbt(tag));
                return Integer.toString(fb.place(w, pos, st, doIt));
            }
            default: return null;
            }
        } catch (Throwable t) {
            String key = blk.getRegistryName() + ":fluidblock" + op;
            if (FAILED.add(key)) {
                Host.log(1, "forge: " + blk.getRegistryName() + " failed as a fluid block (" + op + "): " + t);
                Host.logThrowable(t);
            }
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** FluidRegistry.getRegisteredFluids of the Forge side, for the Lua API's FluidRegistry: one line per fluid,
     *  name, density, temperature, viscosity, luminosity, gaseous (0/1), its block's id (-1 none), its still texture,
     *  whether it has a bucket (FluidRegistry.getBucketFluids: the universal bucket both front ends share) and
     *  isLighterThanAir (ModelDynBucket's flipGas), and doesVaporize (its block's material: Fluid.doesVaporize of a
     *  bucket's worth), tab separated */
    private static boolean vaporizes(net.minecraftforge.fluids.Fluid f) {
        try { return f.doesVaporize(new net.minecraftforge.fluids.FluidStack(f, net.minecraftforge.fluids.Fluid.BUCKET_VOLUME)); }
        catch (Throwable t) { return false; }
    }

    static String fluids() {
        StringBuilder sb = new StringBuilder();
        try {
            for (net.minecraftforge.fluids.Fluid f : net.minecraftforge.fluids.FluidRegistry.getRegisteredFluids().values()) {
                Block b = f.getBlock();
                sb.append(f.getName()).append('\t').append(f.getDensity()).append('\t').append(f.getTemperature())
                  .append('\t').append(f.getViscosity()).append('\t').append(f.getLuminosity()).append('\t')
                  .append(f.isGaseous() ? 1 : 0).append('\t').append(b == null ? -1 : Block.getIdFromBlock(b))
                  .append('\t').append(f.getStill() == null ? "" : f.getStill().toString())
                  .append('\t').append(net.minecraftforge.fluids.FluidRegistry.getBucketFluids().contains(f) ? 1 : 0)
                  .append('\t').append(f.isLighterThanAir() ? 1 : 0)
                  .append('\t').append(vaporizes(f) ? 1 : 0).append('\n');
            }
        } catch (Throwable t) {
            Host.log(1, "forge: FluidRegistry: " + t);
        }
        return sb.toString();
    }
}
