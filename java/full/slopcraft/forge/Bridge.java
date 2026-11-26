/* Bridge - the Java side of every crossing between a Forge mod and the engine.
 *
 * Downward (a mod's code reaching the game): the bridged vanilla classes - World, Entity and the rest - call the
 * static methods in the first half, which put the engine's names on things and call NativeBridge.
 *
 * Upward (the game reaching a mod's code): src/forge/forge_bridge.c calls the static methods in the second half
 * when an item is used, a block drops, an entity is created or ticks. Each finds the Java object the engine's
 * handle stands for (Registrar), builds the views the call needs (Peers), sets the logical side, and runs the
 * mod's method exactly as vanilla's code would have called it. A mod's exception is caught here, logged with the
 * mod it came from, and answered as if nothing had been overridden: it never reaches the engine. */
package slopcraft.forge;

import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.SharedMonsterAttributes;
import net.minecraft.entity.ai.attributes.IAttribute;
import net.minecraft.entity.ai.attributes.IAttributeInstance;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.util.ActionResult;
import net.minecraft.util.EnumActionResult;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.EnumHand;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.World;

public final class Bridge {
    private Bridge() {}

    // ================================================================== downward: the bridged classes call these

    public static String translate(String key) { return NativeBridge.translate(key); }
    public static boolean hasTranslation(String key) { return NativeBridge.hasTranslation(key); }

    public static int getState(int dim, boolean remote, int x, int y, int z) { return NativeBridge.getState(dim, remote, x, y, z); }
    public static boolean setState(int dim, boolean remote, int x, int y, int z, int legacy, int flags) {
        return NativeBridge.setState(dim, remote, x, y, z, legacy, flags);
    }
    public static boolean rainingAt(int dim, boolean remote, int x, int y, int z) { return NativeBridge.rainingAt(dim, remote, x, y, z); }
    /** whether the chunk holding block x, z is loaded in that world */
    public static boolean isLoaded(int dim, boolean remote, int x, int z) { return NativeBridge.getState(dim, remote, x, -1, z) >= 0; }
    public static long[] worldInfo(int dim, boolean remote) {
        long[] v = NativeBridge.worldInfo(dim, remote);
        return v != null ? v : new long[6];
    }
    /** the engine's world border of that world (NativeBridge.worldBorder), null when the world is not there */
    public static double[] worldBorder(int dim, boolean remote) {
        double[] v = NativeBridge.worldBorder(dim, remote);
        return v != null && v.length >= 11 && v[10] != 0 ? v : null;
    }

    public static double[] entityState(Entity e) { return NativeBridge.entity(e.world.sc_dim, e.world.isRemote, e.sc_id); }
    /** the same into out, which the caller keeps: ENTITY_FIELDS long, the 54 above and then, for a player, [54] 1 and
     *  [55..65] what Engine.abilities gives */
    public static final int ENTITY_FIELDS = 66;
    public static double[] entityState(Entity e, double[] out) { NativeBridge.entityInto(e.world.sc_dim, e.world.isRemote, e.sc_id, out); return out; }
    public static void entityMove(Entity e) {
        NativeBridge.entityMove(e.world.sc_dim, e.world.isRemote, e.sc_id, e.posX, e.posY, e.posZ, e.motionX, e.motionY, e.motionZ);
    }
    public static boolean entityAttack(Entity e, String damageType, float amount) {
        return NativeBridge.entityAttack(e.world.sc_dim, e.world.isRemote, e.sc_id, damageType, amount);
    }
    public static void entityKill(Entity e) { NativeBridge.entityKill(e.world.sc_dim, e.world.isRemote, e.sc_id); }

    /** vanilla's DamageSource as the engine's: {immediate entity id, true source id, the engine's flags} */
    public static int[] sourceIds(net.minecraft.util.DamageSource s) {
        int[] r = {-1, -1, 0};
        if (s == null) return r;
        Entity imm = s.getImmediateSource(), src = s.getTrueSource();
        r[0] = imm != null && imm.sc_bound ? imm.sc_id : -1;
        r[1] = src != null && src.sc_bound ? src.sc_id : -1;
        int f = 0;
        if (s.isProjectile()) f |= 1;
        if (s.isFireDamage()) f |= 2;
        if (s.isExplosion()) f |= 4;
        if (s.isMagicDamage()) f |= 8;
        if (s.isUnblockable()) f |= 16;
        if (s.isDamageAbsolute()) f |= 32;
        if (s.canHarmInCreative()) f |= 64;
        if (s.isDifficultyScaled()) f |= 128;
        if (s instanceof net.minecraft.util.EntityDamageSource && ((net.minecraft.util.EntityDamageSource) s).getIsThornsDamage()) f |= 256;
        r[2] = f;
        return r;
    }

    /** Entity.attackEntityFrom reaching the engine: a view's is the engine entity's own (the type's, and a mod's
     *  override of it); a sim's super.attackEntityFrom is the engine's living damage itself */
    public static boolean damage(Entity e, net.minecraft.util.DamageSource source, float amount) {
        if (e == null || !e.sc_bound || e.world == null || source == null) return false;
        int[] ids = sourceIds(source);
        e.sc_push();
        boolean r = SimNative.damage(e.world.sc_dim, e.world.isRemote, e.sc_id, source.getDamageType(), ids[0], ids[1], ids[2], amount, e.sc_sim);
        e.sc_pull();
        return r;
    }

    /** a living thing's equipment in a slot as the engine's NBT bytes (empty: nothing) */
    public static byte[] equipmentBytes(EntityLivingBase e, net.minecraft.inventory.EntityEquipmentSlot slot) {
        byte[] b = NativeBridge.equipment(e.world.sc_dim, e.world.isRemote, e.sc_id, engineSlot(slot));
        return b == null ? new byte[0] : b;
    }
    /** the entity moved to dimension to (its view with it: a player keeps its id, anything else is the engine's copy);
     *  false when it did not move */
    public static boolean changeDimension(Entity e, int to, boolean portal) {
        int id = NativeBridge.changeDimension(e.world.sc_dim, e.sc_id, to, portal);
        if (id < 0) return false;
        Peers.moved(e, to, id);
        e.dimension = to;
        e.isDead = false;
        return true;
    }
    public static void teleport(Entity e, double x, double y, double z, float yaw, float pitch) {
        NativeBridge.teleport(e.world.sc_dim, e.sc_id, x, y, z, yaw, pitch);
    }
    public static void placeInPortal(Entity e, float yaw) { NativeBridge.placeInPortal(e.world.sc_dim, e.sc_id, yaw); }
    public static boolean placeInExistingPortal(Entity e, float yaw) {
        return NativeBridge.placeInExistingPortal(e.world.sc_dim, e.sc_id, yaw);
    }
    public static boolean makePortal(Entity e) { return NativeBridge.makePortal(e.world.sc_dim, e.sc_id); }
    public static void setHealth(EntityLivingBase e, float health) {
        Sim.prop(e, "health", true, health);
    }

    /** The stack in a player's hand, as a real vanilla ItemStack of the Java item the engine's id stands for. */
    public static ItemStack heldItem(EntityLivingBase e, EnumHand hand) {
        int[] v = NativeBridge.held(e.world.sc_dim, e.world.isRemote, e.sc_id, hand == EnumHand.OFF_HAND ? 1 : 0);
        if (v == null || v[0] == 0 || v[1] <= 0) return ItemStack.EMPTY;
        Item it = Registrar.javaItem(v[0]);
        return it == null ? ItemStack.EMPTY : new ItemStack(it, v[1], v[2]);
    }

    private static int engineSlot(net.minecraft.inventory.EntityEquipmentSlot s) {
        return s.getSlotType() == net.minecraft.inventory.EntityEquipmentSlot.Type.HAND ? s.getIndex() : 2 + s.getIndex();
    }

    /** A living entity's equipment in a slot, from the engine (a mob's or a player's) */
    public static ItemStack equipment(EntityLivingBase e, net.minecraft.inventory.EntityEquipmentSlot slot) {
        return stackFromNbt(NativeBridge.equipment(e.world.sc_dim, e.world.isRemote, e.sc_id, engineSlot(slot)));
    }

    public static void setEquipment(EntityLivingBase e, net.minecraft.inventory.EntityEquipmentSlot slot, ItemStack s) {
        NativeBridge.setEquipment(e.world.sc_dim, e.sc_id, engineSlot(slot), stackToNbt(s));
    }

    /** A stack as the engine's NBT reads it (ItemStack.writeToNBT in a root compound), and back: registry names, so
     *  a mod item is the same item on both sides whatever numbers either gave it, and the tag (enchantments, a
     *  mod's own data) crosses whole. An empty stack is a zero-length array. */
    public static byte[] stackToNbt(ItemStack s) {
        if (s == null || s.isEmpty()) return new byte[0];
        try {
            java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
            net.minecraft.nbt.CompressedStreamTools.write(s.writeToNBT(new net.minecraft.nbt.NBTTagCompound()), new java.io.DataOutputStream(bo));
            return bo.toByteArray();
        } catch (java.io.IOException e) {
            return new byte[0];
        }
    }

    public static ItemStack stackFromNbt(byte[] b) {
        if (b == null || b.length == 0) return ItemStack.EMPTY;
        try {
            net.minecraft.nbt.NBTTagCompound c = net.minecraft.nbt.CompressedStreamTools.read(new java.io.DataInputStream(new java.io.ByteArrayInputStream(b)));
            ItemStack s = new ItemStack(c);
            return s.isEmpty() ? ItemStack.EMPTY : s;
        } catch (java.io.IOException | RuntimeException e) {
            return ItemStack.EMPTY;
        }
    }

    // ================================================================== upward: src/forge/forge_bridge.c calls these

    /** ForgeEventFactory.onApplyBonemeal, as ItemDye.applyBonemeal begins: BonemealEvent for the block the player
     *  uses bone meal on. 1 when a handler allowed it (the meal is used), -1 when it cancelled it, 0 otherwise. */
    public static int bonemeal(int dim, boolean remote, int playerId, int x, int y, int z, int hand) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            net.minecraft.world.World w = Peers.world(dim, remote);
            net.minecraft.entity.player.EntityPlayer p = playerId >= 0 ? Peers.player(w, playerId) : null;
            if (p == null) return 0;
            net.minecraft.util.math.BlockPos pos = new net.minecraft.util.math.BlockPos(x, y, z);
            net.minecraft.util.EnumHand h = hand == 1 ? net.minecraft.util.EnumHand.OFF_HAND : net.minecraft.util.EnumHand.MAIN_HAND;
            net.minecraftforge.event.entity.player.BonemealEvent e =
                new net.minecraftforge.event.entity.player.BonemealEvent(p, w, pos, w.getBlockState(pos), h, p.getHeldItem(h));
            if (net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(e)) return -1;
            return e.getResult() == net.minecraftforge.fml.common.eventhandler.Event.Result.ALLOW ? 1 : 0;
        } catch (Throwable t) {
            Host.log(1, "forge: BonemealEvent failed: " + t);
            return 0;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** ForgeEventFactory.onBucketUse, as ItemBucket.onItemRightClick begins: FillBucketEvent for the player's bucket
     *  and what it points at (hit 0 nothing, 1 a block, 2 an entity). null: no handler decided (vanilla's bucket goes
     *  on); {1}: cancelled; {2, filled bucket as NBT}: a handler allowed it (the universal bucket picking up a Forge
     *  fluid) - the engine then does what onBucketUse does with it (the creative rule, the stack, the inventory). */
    public static byte[] fillBucket(int dim, boolean remote, int playerId, int hand, byte[] stack, int hit, int x, int y,
                                    int z, int face, double hx, double hy, double hz) {
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            net.minecraft.world.World w = Peers.world(dim, remote);
            net.minecraft.entity.player.EntityPlayer p = Peers.player(w, playerId);
            if (p == null) return null;
            ItemStack st = stackFromNbt(stack);
            net.minecraft.util.math.RayTraceResult r = null;
            if (hit == 1) r = new net.minecraft.util.math.RayTraceResult(new net.minecraft.util.math.Vec3d(hx, hy, hz),
                                                                         net.minecraft.util.EnumFacing.byIndex(face), new net.minecraft.util.math.BlockPos(x, y, z));
            net.minecraftforge.event.entity.player.FillBucketEvent e = new net.minecraftforge.event.entity.player.FillBucketEvent(p, st, w, r);
            if (net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(e)) return new byte[] {1};
            if (e.getResult() != net.minecraftforge.fml.common.eventhandler.Event.Result.ALLOW) return null;
            byte[] f = stackToNbt(e.getFilledBucket());
            byte[] out = new byte[f.length + 1];
            out[0] = 2;
            System.arraycopy(f, 0, out, 1, f.length);
            return out;
        } catch (Throwable t) {
            Host.log(1, "forge: FillBucketEvent failed: " + t);
            Host.logThrowable(t);
            return null;
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** A Forge item used by a player: Item.onItemUse on a block, Item.onItemRightClick in the air - one or the
     *  other, as the engine's own controller asks (it falls through to the second when the first says PASS).
     *  1 when the item answered SUCCESS. */
    public static int itemUse(int handle, int entityId, int dim, boolean remote, boolean onBlock,
                              int x, int y, int z, int hand, int face, float hx, float hy, float hz) {
        Item item = Registrar.itemByHandle(handle);
        if (item == null) return 0;
        World w = Peers.world(dim, remote);
        EntityPlayer p = Peers.player(w, entityId);
        if (p == null) return 0;
        EnumHand h = hand == 1 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        ItemStack before = p.getHeldItem(h).copy();
        try {
            if (onBlock) {
                EnumActionResult r = item.onItemUse(p, w, new BlockPos(x, y, z), h, EnumFacing.byIndex(face), hx, hy, hz);
                return r == EnumActionResult.SUCCESS ? 1 : 0;
            }
            ActionResult<ItemStack> r = item.onItemRightClick(w, p, h);
            if (Sim.TRACE) Host.log(0, "sim itemUse " + item.getRegistryName() + (remote ? " (client)" : "") + " -> " + (r == null ? null : r.getType())
                                       + " active " + p.isHandActive());
            if (Sim.TRACE && r != null && r.getType() == EnumActionResult.FAIL) {
                StringBuilder b = new StringBuilder("sim inventory:");
                for (int i = 0; i < p.inventory.getSizeInventory(); i++) { ItemStack st = p.inventory.getStackInSlot(i); if (!st.isEmpty()) b.append(' ').append(i).append('=').append(st).append('/').append(st.getItem().getClass().getSimpleName()); }
                Host.log(0, b.toString());
            }
            if (r != null && r.getResult() != null && r.getResult() != p.getHeldItem(h)) p.setHeldItem(h, r.getResult());
            return r != null && r.getType() == EnumActionResult.SUCCESS ? 1 : 0;
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOf(item), "using " + item.getRegistryName(), t);
            return 0;
        } finally {
            // PlayerInteractionManager: in creative a use leaves the stack's count and damage as they were
            if (p.capabilities.isCreativeMode && !before.isEmpty()) {
                ItemStack now = p.getHeldItem(h);
                if (now.isEmpty() || now.getItem() != before.getItem()) p.setHeldItem(h, before);
                else { now.setCount(before.getCount()); now.setItemDamage(before.getItemDamage()); }
            }
            p.inventory.sc_flush();
            p.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    /** A Forge block's drop: what = 0 the item (an engine item id), 1 how many, 2 its damage. */
    public static int blockDrop(int handle, int what, int meta, int fortune) {
        net.minecraft.block.Block b = Registrar.blockByHandle(handle);
        if (b == null) return what == 1 ? 1 : 0;
        try {
            net.minecraft.block.state.IBlockState s = b.getStateFromMeta(meta);
            java.util.Random r = new java.util.Random();
            switch (what) {
                case 0: {
                    Item it = b.getItemDropped(s, r, fortune);
                    return it == null ? 0 : Registrar.engineItemId(it);
                }
                case 1: return b.quantityDropped(s, fortune, r);
                default: return b.damageDropped(s);
            }
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOf(b), "dropping " + b.getRegistryName(), t);
            return what == 1 ? 1 : 0;
        }
    }

    /** The state of a Forge block at pos as the world has it (the exact state a mod set), else its meta's. */
    private static net.minecraft.block.state.IBlockState stateAt(World w, BlockPos pos, net.minecraft.block.Block b, int meta) {
        net.minecraft.block.state.IBlockState s = w.getBlockState(pos);
        return s.getBlock() == b ? s : b.getStateFromMeta(meta);
    }

    /** Block.dropBlockAsItemWithChance, the mod's: getDrops (a machine's tile entity, still in the world, adds its
     *  inventory), BlockEvent.HarvestDropsEvent, spawnAsEntity. What explosions (chance 1/size) and
     *  World.destroyBlock (/setblock destroy) call before the block goes. 1 when it ran. */
    public static int blockDropChance(int handle, int dim, int x, int y, int z, int meta, float chance, int fortune) {
        net.minecraft.block.Block b = Registrar.blockByHandle(handle);
        if (b == null) return 0;
        World w = Peers.world(dim, false);
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            BlockPos pos = new BlockPos(x, y, z);
            b.dropBlockAsItemWithChance(w, pos, stateAt(w, pos, b, meta), chance, fortune);
            return 1;
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOf(b), "dropping " + b.getRegistryName(), t);
            return 1;                  // what it spawned before it failed is all it drops, as under Forge
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    /** PlayerInteractionManager.tryHarvestBlock for a Forge block, after BlockEvent.BreakEvent and the break effect:
     *  the tile entity first, then removeBlock (Block.removedByPlayer - onBlockHarvested, the block set to air and so
     *  breakBlock - then onPlayerDestroy), then, when the block came out and the player can harvest it,
     *  Block.harvestBlock with that tile entity and a copy of the tool, which drops through getDrops. Creative mode
     *  comes with canHarvest false (removeBlock(pos) in creative). removedByPlayer's answer, or -1 when nothing
     *  happened and the engine should break the block itself. */
    public static int blockHarvest(int handle, int dim, int x, int y, int z, int meta, int playerId, boolean canHarvest) {
        net.minecraft.block.Block b = Registrar.blockByHandle(handle);
        if (b == null) return -1;
        World w = Peers.world(dim, false);
        EntityPlayer p = Peers.player(w, playerId);
        if (p == null) return -1;
        BlockPos pos = new BlockPos(x, y, z);
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            net.minecraft.block.state.IBlockState s = stateAt(w, pos, b, meta);
            net.minecraft.tileentity.TileEntity te = w.getTileEntity(pos);
            ItemStack held = p.getHeldItemMainhand();
            ItemStack tool = held.isEmpty() ? ItemStack.EMPTY : held.copy();
            boolean removed = b.removedByPlayer(s, w, pos, p, canHarvest);
            if (removed) b.onPlayerDestroy(w, pos, s);
            if (removed && canHarvest) b.harvestBlock(w, p, pos, s, te, tool);
            return removed ? 1 : 0;
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOf(b), "breaking " + b.getRegistryName(), t);
            return w.getBlockState(pos).getBlock() == b ? -1 : 1;
        } finally {
            p.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    private static final IAttribute[] ATTRS = {
        SharedMonsterAttributes.MAX_HEALTH, SharedMonsterAttributes.MOVEMENT_SPEED, SharedMonsterAttributes.ATTACK_DAMAGE,
        SharedMonsterAttributes.FOLLOW_RANGE, SharedMonsterAttributes.KNOCKBACK_RESISTANCE, SharedMonsterAttributes.ARMOR,
        SharedMonsterAttributes.ARMOR_TOUGHNESS,
    };
    private static final java.util.Map<Integer, float[]> ATTRIBUTE_CACHE = new java.util.HashMap<>();

    /** The attributes a Forge entity class's applyEntityAttributes sets, found once per class by constructing one
     *  instance of it (not bound to anything in the engine) and reading them back. NaN for an attribute the class
     *  left at the default the constructor registered it with: the engine keeps its base type's value for it. */
    public static float[] entityCreated(int handle) {
        return ATTRIBUTE_CACHE.computeIfAbsent(handle, h -> {
            float[] out = new float[ATTRS.length];
            java.util.Arrays.fill(out, Float.NaN);
            Class<? extends Entity> cls = Registrar.entityClassByHandle(h);
            if (cls == null) return out;
            try {
                Entity e = Peers.construct(cls, Peers.world(0, false));
                if (e instanceof EntityLivingBase) {
                    EntityLivingBase l = (EntityLivingBase) e;
                    for (int i = 0; i < ATTRS.length; i++) {
                        IAttributeInstance a = l.getEntityAttribute(ATTRS[i]);
                        if (a != null && a.getBaseValue() != ATTRS[i].getDefaultValue()) out[i] = (float) a.getBaseValue();
                    }
                }
            } catch (Throwable t) {
                Host.fail(Registrar.ownerOfEntity(h), "constructing " + cls.getName(), t);
            }
            return out;
        });
    }

    public static double[] move(Entity e, int type, double x, double y, double z) {
        return NativeBridge.move(e.world.sc_dim, e.world.isRemote, e.sc_id, type, x, y, z);
    }

    public static void portalCooldown(Entity e) { NativeBridge.portalCooldown(e.world.sc_dim, e.world.isRemote, e.sc_id, e.timeUntilPortal); }

    public static void pose(Entity e) {
        NativeBridge.pose(e.world.sc_dim, e.world.isRemote, e.sc_id, e.rotationYaw, e.rotationPitch, e.width, e.height, e.noClip);
    }

    /* ---- riding: the engine's */
    public static boolean ride(Entity e, Entity vehicle, boolean force) {
        return NativeBridge.ride(e.world.sc_dim, e.world.isRemote, e.sc_id, vehicle == null ? -1 : vehicle.sc_id, force);
    }
    public static int[] riding(Entity e) { return NativeBridge.riding(e.world.sc_dim, e.world.isRemote, e.sc_id); }
    /** The engine's count of changes to any entity's riding or passengers, read without crossing (Entity.sc_riding
     *  keeps what riding gave while it stays the same); NO_EPOCH when the engine does not share it. */
    public static final int NO_EPOCH = Integer.MIN_VALUE;
    private static java.nio.ByteBuffer ridingEpoch;
    private static boolean ridingEpochTried;
    public static int ridingEpoch() {
        java.nio.ByteBuffer b = ridingEpoch;
        if (b == null) {
            if (ridingEpochTried) return NO_EPOCH;
            try {
                java.nio.ByteBuffer r = NativeBridge.ridingEpoch();
                if (r != null) ridingEpoch = b = r.order(java.nio.ByteOrder.nativeOrder());
            } catch (Throwable t) { /* an engine without it: every call asks */ }
            ridingEpochTried = true;
            if (b == null) return NO_EPOCH;
        }
        int v = b.getInt(0);
        return v == NO_EPOCH ? NO_EPOCH + 1 : v;
    }

    /** a player's right click on a Forge entity: its processInitialInteract */
    public static boolean entityInteract(int handle, int entityId, int dim, int playerId, int hand) {
        World w = Peers.world(dim, false);
        Entity e = Peers.entity(w, entityId, handle);
        EntityPlayer p = Peers.player(w, playerId);
        if (e == null || p == null) return false;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            boolean r = e.processInitialInteract(p, hand == 1 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND);
            return r;
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOfEntity(handle), "interacting with " + e.getClass().getName(), t);
            return false;
        } finally {
            e.sc_push();
            p.inventory.sc_flush();
            p.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    /** a player's hit on an entity of a mod's own kind: its attackEntityFrom */
    public static boolean entityAttacked(int handle, int entityId, int dim, int playerId, float amount) {
        World w = Peers.world(dim, false);
        Entity e = Peers.entity(w, entityId, handle);
        EntityPlayer p = Peers.player(w, playerId);
        if (e == null || p == null) return false;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            return e.attackEntityFrom(net.minecraft.util.DamageSource.causePlayerDamage(p), amount);
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOfEntity(handle), "hitting " + e.getClass().getName(), t);
            return false;
        } finally {
            e.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    /** any damage to an entity whose mod has its own attackEntityFrom: vanilla's DamageSource for the engine's */
    public static boolean entityDamaged(int handle, int entityId, int dim, boolean remote, String type, int immediateId,
                                        int sourceId, int flags, float amount) {
        World w = Peers.world(dim, remote);
        Entity e = Peers.entity(w, entityId, handle);
        if (e == null) return false;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            Entity immediate = immediateId >= 0 ? Peers.view(w, immediateId) : null;
            Entity source = sourceId >= 0 ? Peers.view(w, sourceId) : null;
            return e.attackEntityFrom(Damage.of(type, immediate, source, flags), amount);
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOfEntity(handle), "damaging " + e.getClass().getName(), t);
            return false;
        } finally {
            e.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    /** EntityTrackerEntry: a player started (added) or stopped seeing an entity whose class has its own
     *  addTrackingPlayer / removeTrackingPlayer (a boss adds the player to its boss bar there) */
    public static void entityTracked(int handle, int entityId, int dim, int playerId, boolean added) {
        World w = Peers.world(dim, false);
        Entity e = Peers.entity(w, entityId, handle);
        Entity p = Peers.view(w, playerId);
        if (e == null || !(p instanceof net.minecraft.entity.player.EntityPlayerMP)) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        try {
            if (added) e.addTrackingPlayer((net.minecraft.entity.player.EntityPlayerMP) p);
            else e.removeTrackingPlayer((net.minecraft.entity.player.EntityPlayerMP) p);
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOfEntity(handle), (added ? "adding" : "removing") + " a player tracking " + e.getClass().getName(), t);
        } finally {
            Host.setLogicalServer(saved);
        }
    }

    private static final java.util.Map<Class<?>, java.lang.reflect.Method> FALL = new java.util.concurrent.ConcurrentHashMap<>();

    /** Entity.updateFallState of a mod's class that has its own; the fall distance it leaves (NaN: none after all) */
    public static float entityFall(int handle, int entityId, int dim, boolean remote, double dy, boolean onGround) {
        World w = Peers.world(dim, remote);
        Entity e = Peers.entity(w, entityId, handle);
        if (e == null) return Float.NaN;
        java.lang.reflect.Method m = FALL.computeIfAbsent(e.getClass(), c -> {
            for (Class<?> k = c; k != null; k = k.getSuperclass())
                for (String n : new String[] {"func_184231_a", "updateFallState"}) {
                    try {
                        java.lang.reflect.Method r = k.getDeclaredMethod(n, double.class, boolean.class,
                            net.minecraft.block.state.IBlockState.class, net.minecraft.util.math.BlockPos.class);
                        r.setAccessible(true);
                        return r;
                    } catch (NoSuchMethodException ignored) { /* further up */ }
                }
            return null;
        });
        if (m == null) return Float.NaN;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            net.minecraft.util.math.BlockPos pos = new net.minecraft.util.math.BlockPos(e).down();
            m.invoke(e, dy, onGround, w.getBlockState(pos), pos);
            return e.fallDistance;
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOfEntity(handle), "the fall of " + e.getClass().getName(), t);
            return Float.NaN;
        } finally {
            e.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    /** a Forge entity's own fields for the engine's saved compound */
    public static byte[] entitySave(int handle, int entityId, int dim, boolean remote) {
        World w = Peers.world(dim, remote);
        Entity e = Peers.entity(w, entityId, handle);
        if (e == null) return new byte[0];
        try { return Entities.save(e); }
        catch (Throwable t) { Host.log(1, "forge: " + e.getClass().getName() + ".writeEntityToNBT failed: " + t); return new byte[0]; }
    }

    /** A Forge entity's tick, after the engine's own tick of its base type: onUpdate's mod half. */
    public static void entityTick(int handle, int entityId, int dim, boolean remote) {
        World w = Peers.world(dim, remote);
        Entity e = Peers.entity(w, entityId, handle);
        if (e == null) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            if (e instanceof net.minecraft.entity.EntityLiving) ((net.minecraft.entity.EntityLiving) e).onLivingUpdate();
            else e.onUpdate();
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOfEntity(handle), "ticking " + e.getClass().getName(), t);
        } finally {
            e.sc_push();
            if (!remote) Entities.sync(e);
            Host.setLogicalServer(saved);
        }
    }
}
