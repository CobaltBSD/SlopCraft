/* Items - a Forge mod's Item answering what the engine asks of it (src/item.h ItemModHooks, src/forge/forge_bridge.c).
 *
 * The engine keeps every stack; for a Forge item it asks the item object what vanilla would: the stack's name
 * (getItemStackDisplayName - IndustrialCraft names each of its subtypes in code), its tooltip (addInformation: an
 * electric tool's charge), its durability bar (showDurabilityBar / getDurabilityForDisplay), how fast it mines a
 * block and whether it harvests it (getDestroySpeed, the Forge harvest rule over getHarvestLevel / getHarvestTool),
 * its stack limit, and onItemUseFirst, which Forge runs before the block's own activation.
 *
 * Also the item's tick in an inventory (onUpdate, onArmorTick), which vanilla's InventoryPlayer runs every tick for
 * every stack: Events calls tickInventory for each player, and what the items changed goes back to the engine. */
package slopcraft.forge;

import java.util.ArrayList;
import java.util.List;

import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.client.util.ITooltipFlag;
import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.util.EnumActionResult;
import net.minecraft.util.EnumFacing;
import net.minecraft.util.EnumHand;
import net.minecraft.util.math.BlockPos;
import net.minecraft.world.World;

public final class Items {
    private Items() {}

    private static java.util.Set<String> FAILED = new java.util.HashSet<>();

    private static void failed(ItemStack s, String what, Throwable t) {
        String key = (s == null || s.isEmpty() ? "?" : String.valueOf(s.getItem().getRegistryName())) + ":" + what;
        if (FAILED.add(key)) { Host.log(1, "forge: " + key + " failed: " + t); Host.logThrowable(t); }
    }

    private static IBlockState state(int block, int meta) {
        Block b = Block.getBlockById(block);
        return b == null ? null : b.getStateFromMeta(meta);
    }

    /** the world a client-side question is asked in: the one the client shows */
    private static World clientWorld() {
        int[] cp = Engine.clientPlayer();
        return cp == null ? null : Peers.world(cp[1], true);
    }

    static String name(byte[] stack) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return null;
        try { return s.getItem().getItemStackDisplayName(s); } catch (Throwable t) { failed(s, "getItemStackDisplayName", t); return null; }
    }

    /** the lines under the name: Item.addInformation, then ItemTooltipEvent (ItemStack.getTooltip's order - the
     *  event's list starts with the name, as vanilla's does; IndustrialCraft adds an electric item's charge there) */
    static String[] info(byte[] stack, boolean advanced) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return null;
        List<String> lines = new ArrayList<>();
        ITooltipFlag flag = advanced ? ITooltipFlag.TooltipFlags.ADVANCED : ITooltipFlag.TooltipFlags.NORMAL;
        String name;
        try { name = s.getDisplayName(); } catch (Throwable t) { name = ""; }
        lines.add(name);
        World w = clientWorld();
        try { s.getItem().addInformation(s, w, lines, flag); } catch (Throwable t) { failed(s, "addInformation", t); }
        try {
            int[] cp = Engine.clientPlayer();
            EntityPlayer p = cp == null || w == null ? null : Peers.player(w, cp[0]);
            net.minecraftforge.event.ForgeEventFactory.onItemTooltip(s, p, lines, flag);
        } catch (Throwable t) { failed(s, "ItemTooltipEvent", t); }
        if (!lines.isEmpty() && name.equals(lines.get(0))) lines.remove(0);
        return lines.toArray(new String[0]);
    }

    /** {show, health * 10000, rgb}: the bar the item draws, or its damage bar */
    static int[] bar(byte[] stack) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return new int[] {0, 0, 0};
        try {
            Item it = s.getItem();
            if (!it.showDurabilityBar(s)) return new int[] {0, 0, 0};
            double used = it.getDurabilityForDisplay(s);
            return new int[] {1, (int) Math.round((1.0 - used) * 10000.0), it.getRGBDurabilityForDisplay(s)};
        } catch (Throwable t) { failed(s, "showDurabilityBar", t); return new int[] {0, 0, 0}; }
    }

    static float destroySpeed(byte[] stack, int block, int meta) {
        ItemStack s = Bridge.stackFromNbt(stack);
        IBlockState st = state(block, meta);
        if (s.isEmpty() || st == null) return Float.NaN;
        try { return s.getItem().getDestroySpeed(s, st); } catch (Throwable t) { failed(s, "getDestroySpeed", t); return Float.NaN; }
    }

    /** ForgeHooks.canHarvestBlock for the stack: the block's harvest tool and level against the item's */
    static int canHarvest(byte[] stack, int block, int meta) {
        ItemStack s = Bridge.stackFromNbt(stack);
        IBlockState st = state(block, meta);
        if (s.isEmpty() || st == null) return -1;
        try {
            if (st.getMaterial().isToolNotRequired()) return 1;
            Item it = s.getItem();
            Block b = st.getBlock();
            String tool = b.getHarvestTool(st);
            if (tool == null) tool = vanillaTool(st);
            if (tool == null) return it.canHarvestBlock(st, s) ? 1 : 0;
            int level = it.getHarvestLevel(s, tool, null, st);
            if (level < 0) return it.canHarvestBlock(st, s) ? 1 : 0;
            return level >= Math.max(0, b.getHarvestLevel(st)) ? 1 : 0;
        } catch (Throwable t) { failed(s, "canHarvestBlock", t); return -1; }
    }

    /** ForgeHooks.initTools' classes for vanilla's blocks, by material, for when the block has none of its own */
    private static String vanillaTool(IBlockState st) {
        net.minecraft.block.material.Material m = st.getMaterial();
        if (m == net.minecraft.block.material.Material.ROCK || m == net.minecraft.block.material.Material.IRON
            || m == net.minecraft.block.material.Material.ANVIL) return "pickaxe";
        if (m == net.minecraft.block.material.Material.GROUND || m == net.minecraft.block.material.Material.GRASS
            || m == net.minecraft.block.material.Material.SAND || m == net.minecraft.block.material.Material.SNOW
            || m == net.minecraft.block.material.Material.CRAFTED_SNOW || m == net.minecraft.block.material.Material.CLAY) return "shovel";
        if (m == net.minecraft.block.material.Material.WOOD) return "axe";
        return null;
    }

    static int stackLimit(byte[] stack) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return -1;
        try { return s.getItem().getItemStackLimit(s); } catch (Throwable t) { failed(s, "getItemStackLimit", t); return -1; }
    }

    /** Item.onItemUseFirst with the stack in the player's hand; 1 when it answered SUCCESS */
    static int useFirst(int handle, int playerId, int dim, boolean remote, int x, int y, int z, int hand, int face,
                        float hx, float hy, float hz) {
        Item item = Registrar.itemByHandle(handle);
        if (item == null) return 0;
        World w = Peers.world(dim, remote);
        EntityPlayer p = Peers.player(w, playerId);
        if (p == null) return 0;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            EnumActionResult r = item.onItemUseFirst(p, w, new BlockPos(x, y, z), EnumFacing.byIndex(face), hx, hy, hz,
                                                     hand == 1 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND);
            return r == EnumActionResult.SUCCESS ? 1 : 0;
        } catch (Throwable t) {
            Host.fail(Registrar.ownerOf(item), "onItemUseFirst of " + item.getRegistryName(), t);
            return 0;
        } finally {
            p.inventory.sc_flush();
            p.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    /** Item.getItemUseAction and getMaxItemUseDuration of a stack: action << 24 | duration (-1: not answered) */
    static int useInfo(byte[] stack) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return -1;
        try {
            net.minecraft.item.EnumAction a = s.getItemUseAction();
            int d = Math.max(0, Math.min(0xFFFFFF, s.getMaxItemUseDuration()));
            return (a == null ? 0 : a.ordinal()) << 24 | d;
        } catch (Throwable t) { failed(s, "getMaxItemUseDuration", t); return -1; }
    }

    /** the local player's use of a Forge item, as the engine's client counts it (EntityLivingBase.updateActiveHand's
     *  client half): op 1 onUsingTick, 2 onPlayerStoppedUsing, 3 onItemUseFinish, 4 the use dropped (the stack
     *  changed under it: resetActiveHand); count the ticks left */
    static void useEvent(int playerId, int dim, boolean remote, int hand, int op, int count) {
        World w = Peers.world(dim, remote);
        EntityPlayer p = Peers.player(w, playerId);
        if (p == null) return;
        if (op == 4) {
            try { p.resetActiveHand(); } catch (Throwable t) { Host.log(1, "forge: resetActiveHand: " + t); }
            return;
        }
        EnumHand h = hand == 1 ? EnumHand.OFF_HAND : EnumHand.MAIN_HAND;
        ItemStack s = p.getHeldItem(h);
        if (s.isEmpty()) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        if (Sim.TRACE && op != 1) Host.log(0, "sim use " + s.getItem().getRegistryName() + " op " + op + " count " + count + (remote ? " (client)" : ""));
        try {
            switch (op) {
                case 1: s.getItem().onUsingTick(s, p, count); break;
                case 2: s.onPlayerStoppedUsing(w, p, count); p.sc_endUse(); break;
                case 3: {
                    ItemStack r = s.onItemUseFinish(w, p);
                    if (r != s) p.setHeldItem(h, r);
                    p.sc_endUse();
                    break;
                }
                default: break;
            }
        } catch (Throwable t) {
            failed(s, op == 1 ? "onUsingTick" : op == 2 ? "onPlayerStoppedUsing" : "onItemUseFinish", t);
        } finally {
            p.inventory.sc_flush();
            p.sc_push();
            Host.setLogicalServer(saved);
        }
    }

    /** InventoryPlayer.decrementAnimations: every Forge item in the player's inventory ticks (onUpdate), and the
     *  armour worn ticks as armour (onArmorTick); what they changed is written back. */
    static void tickInventory(EntityPlayer p) {
        if (p == null || p.world == null || p.inventory == null) return;
        try { p.sc_tickModPotions(); } catch (Throwable t) { Host.log(1, "forge: a mod potion's tick failed: " + t); }
        p.getCooldownTracker().tick();
        try {
            for (int i = 0; i < 41; i++) {
                ItemStack s = p.inventory.getStackInSlot(i);
                if (s.isEmpty() || !isMod(s.getItem())) continue;
                try {
                    if (i >= 36 && i < 40) s.getItem().onArmorTick(p.world, p, s);
                    else s.getItem().onUpdate(s, p.world, p, i < 36 ? i : 0, i == p.inventory.currentItem);
                } catch (Throwable t) { failed(s, i >= 36 && i < 40 ? "onArmorTick" : "onUpdate", t); }
                // EntityPlayerMP.onUpdate: a map in the inventory sends its data to the player (a mod's map - Twilight
                // Forest's magic and maze maps - in its own packet; vanilla's maps are the engine's)
                if (p instanceof net.minecraft.entity.player.EntityPlayerMP && !p.world.isRemote && s.getItem().isMap()
                    && s.getItem() instanceof net.minecraft.item.ItemMapBase) {
                    try {
                        net.minecraft.network.Packet<?> pkt = ((net.minecraft.item.ItemMapBase) s.getItem()).createMapDataPacket(s, p.world, p);
                        if (pkt != null) Net.serverHandler((net.minecraft.entity.player.EntityPlayerMP) p).sendPacket(pkt);
                    } catch (Throwable t) { failed(s, "createMapDataPacket", t); }
                }
            }
        } finally {
            p.inventory.sc_flush();
        }
    }

    private static boolean isMod(Item it) {
        return it != null && it.getRegistryName() != null && !"minecraft".equals(it.getRegistryName().getNamespace());
    }
}
