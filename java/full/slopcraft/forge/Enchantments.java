/* Enchantments - a Forge mod's own Enchantment as one of the engine's (src/mods_reg.h ModEnchDef with a Java handle,
 * src/forge/forge_sim.inc). [r4]
 *
 * Under Forge a mod's enchantment is in Enchantment.REGISTRY beside vanilla's, and everything that walks the registry
 * or asks an enchantment finds it: the enchanting table (EnchantmentHelper.buildEnchantmentList: getMin/
 * MaxEnchantability, canApplyAtEnchantingTable, isTreasureEnchantment, the rarity's weight), the anvil (canApply,
 * isCompatibleWith, getMaxLevel), the loot functions and the librarian's books (the registry, isAllowedOnBooks,
 * isTreasureEnchantment), /enchant (canApply), and the hooks in combat (calcDamageByCreature, calcModifierDamage,
 * onEntityDamaged, onUserHurt). Here those are the engine's (gui_enchant.c, combat.c, loot.c, the villagers) over the
 * engine's registry (mods_reg.c), which holds the mod's enchantment under the id Forge gave it with what never changes
 * read once (table) and what the mod's class decides asked of the object each time (the methods below). */
package slopcraft.forge;

import net.minecraft.enchantment.Enchantment;
import net.minecraft.enchantment.EnumEnchantmentType;
import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.EnumCreatureAttribute;
import net.minecraft.inventory.EntityEquipmentSlot;
import net.minecraft.item.Item;
import net.minecraft.item.ItemStack;
import net.minecraft.util.ResourceLocation;
import net.minecraft.world.World;

public final class Enchantments {
    private Enchantments() {}

    private static final java.util.Set<String> FAILED = new java.util.HashSet<>();

    private static void failed(String what, Throwable t) {
        if (FAILED.add(what + t.getClass().getName())) { Host.log(1, "forge: " + what + " failed: " + t); Host.logThrowable(t); }
    }

    /* Enchantment.applicableEquipmentTypes and canApplyTogether are protected: their SRG name in a mod's world, their
     * MCP one under a deobfuscated shim */
    private static java.lang.reflect.Field slotsField;
    private static java.lang.reflect.Method togetherMethod;

    private static EntityEquipmentSlot[] slots(Enchantment e) {
        try {
            if (slotsField == null) {
                for (String n : new String[] {"field_185263_a", "applicableEquipmentTypes"}) {
                    try { slotsField = Enchantment.class.getDeclaredField(n); break; }
                    catch (NoSuchFieldException ignored) { /* the other name */ }
                }
                if (slotsField != null) slotsField.setAccessible(true);
            }
            return slotsField == null ? new EntityEquipmentSlot[0] : (EntityEquipmentSlot[]) slotsField.get(e);
        } catch (Throwable t) {
            failed(e + "'s slots", t);
            return new EntityEquipmentSlot[0];
        }
    }

    private static Enchantment of(int id) { return Enchantment.getEnchantmentByID(id); }

    /** every enchantment a Forge mod registered, "id name key weight type slots min max treasure curse books"
     *  (tab-separated): type is EnumEnchantmentType's ordinal for vanilla's types, -1 for one of a mod's own
     *  (EnumHelper.addEnchantmentType, whose canEnchantItem the engine asks through typeCan); slots a bit per
     *  EntityEquipmentSlot */
    static String[] table() {
        java.util.List<String> out = new java.util.ArrayList<>();
        int vanillaTypes = 12;   // ALL ... WEARABLE, the engine's ET_* (gui_enchant.c)
        for (Enchantment e : Enchantment.REGISTRY) {
            ResourceLocation rl = Enchantment.REGISTRY.getNameForObject(e);
            if (rl == null || "minecraft".equals(rl.getNamespace()) || EngineThings.isProxy(e)) continue;   // a Lua mod's: the engine's
            int id = Enchantment.getEnchantmentID(e);
            if (id < 0 || id > 32767) continue;
            try {
                int type = e.type == null ? -1 : e.type.ordinal() < vanillaTypes ? e.type.ordinal() : -1;
                int mask = 0;
                for (EntityEquipmentSlot s : slots(e)) if (s != null) mask |= 1 << s.ordinal();
                out.add(id + "\t" + rl + "\t" + e.getName() + "\t" + e.getRarity().getWeight() + "\t" + type + "\t" + mask + "\t"
                        + e.getMinLevel() + "\t" + e.getMaxLevel() + "\t" + (e.isTreasureEnchantment() ? 1 : 0) + "\t"
                        + (e.isCurse() ? 1 : 0) + "\t" + (e.isAllowedOnBooks() ? 1 : 0));
            } catch (Throwable t) {
                failed(rl + "'s properties", t);
            }
        }
        if (!out.isEmpty()) Host.log(0, "forge: " + out.size() + " enchantment(s) of the mods are the engine's");
        return out.toArray(new String[0]);
    }

    /** getMinEnchantability / getMaxEnchantability (max when which is 1) */
    static int enchantability(int id, int level, int which) {
        Enchantment e = of(id);
        try { return e == null ? 0 : which == 1 ? e.getMaxEnchantability(level) : e.getMinEnchantability(level); }
        catch (Throwable t) { failed(e + ".getEnchantability", t); return which == 1 ? 6 + level * 10 : 1 + level * 10; }
    }

    /** canApply (table false) / canApplyAtEnchantingTable (table true) of a stack */
    static boolean canApply(int id, byte[] stack, boolean table) {
        Enchantment e = of(id);
        ItemStack s = Bridge.stackFromNbt(stack);
        if (e == null || s.isEmpty()) return false;
        try { return table ? e.canApplyAtEnchantingTable(s) : e.canApply(s); }
        catch (Throwable t) { failed(e + (table ? ".canApplyAtEnchantingTable" : ".canApply"), t); return false; }
    }

    /** canApplyTogether(other), the protected half of isCompatibleWith */
    static boolean together(int id, int other) {
        Enchantment e = of(id), o = of(other);
        if (e == null || o == null) return e != o;
        try {
            if (togetherMethod == null) {
                for (String n : new String[] {"func_77326_a", "canApplyTogether"}) {
                    try { togetherMethod = Enchantment.class.getDeclaredMethod(n, Enchantment.class); break; }
                    catch (NoSuchMethodException ignored) { /* the other name */ }
                }
                if (togetherMethod != null) togetherMethod.setAccessible(true);
            }
            return togetherMethod != null ? (Boolean) togetherMethod.invoke(e, o) : e.isCompatibleWith(o);
        } catch (Throwable t) {
            failed(e + ".canApplyTogether", t);
            return e != o;
        }
    }

    /** the type's canEnchantItem, for a type of the mod's own (an item by its registry name) */
    static boolean typeCan(int id, String item) {
        Enchantment e = of(id);
        Item it = item == null ? null : Item.getByNameOrId(item);
        if (e == null || e.type == null || it == null) return false;
        try { return e.type.canEnchantItem(it); }
        catch (Throwable t) { failed(e + "'s type.canEnchantItem", t); return false; }
    }

    /** calcDamageByCreature (the engine's creature attribute is EnumCreatureAttribute's ordinal) */
    static float damage(int id, int level, int attr) {
        Enchantment e = of(id);
        EnumCreatureAttribute[] v = EnumCreatureAttribute.values();
        try { return e == null ? 0.0F : e.calcDamageByCreature(level, attr >= 0 && attr < v.length ? v[attr] : EnumCreatureAttribute.UNDEFINED); }
        catch (Throwable t) { failed(e + ".calcDamageByCreature", t); return 0.0F; }
    }

    /** calcModifierDamage for one of the engine's damage sources (Damage.of) */
    static int protection(int id, int level, int dim, String type, int immediate, int source, int flags) {
        Enchantment e = of(id);
        if (e == null) return 0;
        World w = Peers.world(dim, false);
        Entity im = w == null || immediate < 0 ? null : Peers.view(w, immediate);
        Entity src = w == null || source < 0 ? null : Peers.view(w, source);
        try { return e.calcModifierDamage(level, Damage.of(type == null ? "generic" : type, im, src, flags)); }
        catch (Throwable t) { failed(e + ".calcModifierDamage", t); return 0; }
    }

    /** onEntityDamaged (hurt false: EnchantmentHelper.applyArthropodEnchantments) / onUserHurt (hurt true:
     *  applyThornEnchantments), on the server's entities, with what they did sent back */
    static void effect(int id, boolean hurt, int dim, int user, int other, int level) {
        Enchantment e = of(id);
        World w = Peers.world(dim, false);
        Entity u = w == null ? null : Peers.view(w, user);
        Entity o = w == null || other < 0 ? null : Peers.view(w, other);
        if (e == null || !(u instanceof EntityLivingBase)) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        Peers.enter();
        try {
            if (hurt) e.onUserHurt((EntityLivingBase) u, o, level);
            else e.onEntityDamaged((EntityLivingBase) u, o, level);
        } catch (Throwable t) {
            failed(e + (hurt ? ".onUserHurt" : ".onEntityDamaged"), t);
        } finally {
            if (u instanceof net.minecraft.entity.player.EntityPlayer) ((net.minecraft.entity.player.EntityPlayer) u).inventory.sc_flush();
            u.sc_push();
            if (o != null && o != u) o.sc_push();
            Peers.exit();
            Host.setLogicalServer(saved);
        }
    }
}
