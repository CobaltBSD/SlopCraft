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

    /* ---- equipment: a mod's armour and weapons, worn and held in the engine's slots ---------------------------- */

    private static final net.minecraft.inventory.EntityEquipmentSlot[] SLOTS = net.minecraft.inventory.EntityEquipmentSlot.values();

    /** Forge's EntityLiving.getSlotForItemStack for the stack: Item.getEquipmentSlot(stack), else vanilla's rule (a
     *  pumpkin or skull on the head, an ItemArmor in its armorType, an elytra on the chest, a shield - isShield - in
     *  the off hand, the main hand otherwise). slot | flags << 8 (bit 0 ItemArmor, bit 1 ISpecialArmor), -1 none. */
    static int equipSlot(byte[] stack) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return -1;
        try {
            Item it = s.getItem();
            net.minecraft.inventory.EntityEquipmentSlot slot = it.getEquipmentSlot(s);
            if (slot == null) {
                if (it == Item.getItemFromBlock(net.minecraft.init.Blocks.PUMPKIN) || it == net.minecraft.init.Items.SKULL)
                    slot = net.minecraft.inventory.EntityEquipmentSlot.HEAD;
                else if (it instanceof net.minecraft.item.ItemArmor) slot = ((net.minecraft.item.ItemArmor) it).armorType;
                else if (it == net.minecraft.init.Items.ELYTRA) slot = net.minecraft.inventory.EntityEquipmentSlot.CHEST;
                else slot = it.isShield(s, null) ? net.minecraft.inventory.EntityEquipmentSlot.OFFHAND
                                                 : net.minecraft.inventory.EntityEquipmentSlot.MAINHAND;
            }
            int flags = (it instanceof net.minecraft.item.ItemArmor ? 1 : 0)
                      | (it instanceof net.minecraftforge.common.ISpecialArmor ? 2 : 0);
            return slot.ordinal() | flags << 8;
        } catch (Throwable t) { failed(s, "getEquipmentSlot", t); return -1; }
    }

    /** SlotArmor.isItemValid: Item.isValidArmor(stack, armorType, entity); 1 / 0, -1 not answered */
    static int validArmor(byte[] stack, int slot, int entityId, int dim, boolean remote) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty() || slot < 0 || slot >= SLOTS.length) return -1;
        net.minecraft.entity.Entity e = null;
        try {
            if (entityId >= 0) e = Peers.view(Peers.world(dim, remote), entityId);
            else {
                World w = clientWorld();
                int[] cp = Engine.clientPlayer();
                if (w != null && cp != null) e = Peers.player(w, cp[0]);
            }
        } catch (Throwable ignored) { /* no entity to say */ }
        try { return s.getItem().isValidArmor(s, SLOTS[slot], e) ? 1 : 0; }
        catch (Throwable t) { failed(s, "isValidArmor", t); return -1; }
    }

    /** Item.getAttributeModifiers(slot, stack) - Forge's ItemStack.getAttributeModifiers without an NBT list, which
     *  the engine reads itself: "name|uuidMost|uuidLeast|amount|operation" each, or null for no answer */
    static String[] attributes(byte[] stack, int slot) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty() || slot < 0 || slot >= SLOTS.length) return null;
        try {
            com.google.common.collect.Multimap<String, net.minecraft.entity.ai.attributes.AttributeModifier> m =
                s.getItem().getAttributeModifiers(SLOTS[slot], s);
            List<String> out = new ArrayList<>();
            if (m != null)
                for (java.util.Map.Entry<String, net.minecraft.entity.ai.attributes.AttributeModifier> e : m.entries()) {
                    net.minecraft.entity.ai.attributes.AttributeModifier a = e.getValue();
                    if (a == null || e.getKey() == null) continue;
                    java.util.UUID u = a.getID();
                    out.add(e.getKey() + "|" + u.getMostSignificantBits() + "|" + u.getLeastSignificantBits() + "|"
                            + a.getAmount() + "|" + a.getOperation());
                }
            return out.toArray(new String[0]);
        } catch (Throwable t) { failed(s, "getAttributeModifiers", t); return null; }
    }

    /** LayerArmorBase.getArmorResource with Forge's hook, for an ItemArmor the engine draws on vanilla's biped
     *  armour model: "location|rgb|flags", rgb the colour of a piece with an overlay (hasOverlay: getColor) or -1,
     *  flags bit 0 hasOverlay; null when the item is no ItemArmor */
    static String armorTexture(byte[] stack, int slot, boolean overlay, int entityId, int dim) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty() || slot < 0 || slot >= SLOTS.length || !(s.getItem() instanceof net.minecraft.item.ItemArmor)) return null;
        net.minecraft.item.ItemArmor a = (net.minecraft.item.ItemArmor) s.getItem();
        net.minecraft.inventory.EntityEquipmentSlot es = SLOTS[slot];
        net.minecraft.entity.Entity e = null;
        try {
            World w = Peers.world(dim, true);
            if (w != null && entityId >= 0) e = Peers.view(w, entityId);
            if (e == null) {
                int[] cp = Engine.clientPlayer();
                World cw = clientWorld();
                if (cw != null && cp != null) e = Peers.player(cw, cp[0]);
            }
        } catch (Throwable ignored) { /* drawn without one */ }
        try {
            String texture = a.getArmorMaterial().getName(), domain = "minecraft";
            int idx = texture.indexOf(':');
            if (idx != -1) { domain = texture.substring(0, idx); texture = texture.substring(idx + 1); }
            String def = String.format("%s:textures/models/armor/%s_layer_%d%s.png", domain, texture,
                                       es == net.minecraft.inventory.EntityEquipmentSlot.LEGS ? 2 : 1, overlay ? "_overlay" : "");
            String loc = net.minecraftforge.client.ForgeHooksClient.getArmorTexture(e, s, def, es, overlay ? "overlay" : null);
            boolean hasOverlay = a.hasOverlay(s);
            int rgb = hasOverlay ? a.getColor(s) & 0xFFFFFF : -1;
            return loc + "|" + rgb + "|" + (hasOverlay ? 1 : 0);
        } catch (Throwable t) { failed(s, "getArmorTexture", t); return null; }
    }

    /** Forge's EntityPlayer.damageEntity armour step: ISpecialArmor.ArmorProperties.applyArmor over the player's
     *  armour, which absorbs and damages the pieces by their own rules; the damage left, NaN for no answer */
    static float applyArmor(int entityId, int dim, boolean remote, String type, int immediateId, int sourceId, int flags,
                            float damage) {
        World w = Peers.world(dim, remote);
        EntityPlayer p = w == null ? null : Peers.player(w, entityId);
        if (p == null) return Float.NaN;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        try {
            net.minecraft.entity.Entity imm = immediateId >= 0 ? Peers.view(w, immediateId) : null;
            net.minecraft.entity.Entity src = sourceId >= 0 ? Peers.view(w, sourceId) : null;
            net.minecraft.util.DamageSource ds = Damage.of(type, imm, src, flags);
            return net.minecraftforge.common.ISpecialArmor.ArmorProperties.applyArmor(p, p.inventory.armorInventory, ds, damage);
        } catch (Throwable t) {
            Host.log(1, "forge: ArmorProperties.applyArmor failed: " + t);
            Host.logThrowable(t);
            return Float.NaN;
        } finally {
            p.inventory.sc_flush();
            Host.setLogicalServer(saved);
        }
    }

    /** ContainerRepair.updateRepairOutput's question: Item.getIsRepairable(toRepair, repair); 1 / 0, -1 none */
    static int repairable(byte[] tool, byte[] material) {
        ItemStack t = Bridge.stackFromNbt(tool), m = Bridge.stackFromNbt(material);
        if (t.isEmpty()) return -1;
        try { return t.getItem().getIsRepairable(t, m) ? 1 : 0; }
        catch (Throwable e) { failed(t, "getIsRepairable", e); return -1; }
    }

    /** [fgmisc] Item.getEntityLifespan(stack, world): the engine's EntityItem constructor (entity.c entity_spawn_item) */
    static int entityLifespan(byte[] stack, int dim) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return -1;
        try { return s.getItem().getEntityLifespan(s, Peers.world(dim, false)); }
        catch (Throwable e) { failed(s, "getEntityLifespan", e); return -1; }
    }

    private static boolean isMod(Item it) {
        return it != null && it.getRegistryName() != null && !"minecraft".equals(it.getRegistryName().getNamespace());
    }
}
