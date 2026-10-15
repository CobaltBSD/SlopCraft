/* Potions - a Forge mod's own Potion as an effect of the engine's (entity.h ModPotionHooks, src/forge/forge_sim.inc).
 *
 * Under Forge a mod's potion is a PotionEffect on the entity like vanilla's: EntityLivingBase.updatePotionEffects
 * counts it down and runs its isReady / performEffect, onNewPotionEffect puts its attribute modifiers on the entity,
 * EntityPlayerMP sends it to the client (SPacketEntityEffect, by its registry id), and GuiIngameForge and
 * InventoryEffectRenderer let it draw itself (renderHUDEffect, renderInventoryEffect). Here the engine keeps the
 * effect - its countdown, the packets, saving, the HUD frame and the inventory panel - under the potion's registry
 * id, and asks this class what the mod's object says and does. */
package slopcraft.forge;

import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.ai.attributes.AttributeModifier;
import net.minecraft.entity.ai.attributes.IAttribute;
import net.minecraft.potion.Potion;
import net.minecraft.potion.PotionEffect;
import net.minecraft.world.World;

public final class Potions {
    private Potions() {}

    private static final java.util.Set<String> FAILED = new java.util.HashSet<>();

    private static void failed(String what, Throwable t) {
        if (FAILED.add(what + t.getClass().getName())) { Host.log(1, "forge: " + what + " failed: " + t); Host.logThrowable(t); }
    }

    /** every potion a mod registered, "id name key color bad beneficial instant icon" (tab-separated) */
    static String[] table() {
        java.util.List<String> out = new java.util.ArrayList<>();
        for (Potion p : Potion.REGISTRY) {
            net.minecraft.util.ResourceLocation rl = Potion.REGISTRY.getNameForObject(p);
            if (rl == null || "minecraft".equals(rl.getNamespace()) || EngineThings.isProxy(p)) continue;   // a Lua mod's: the engine's
            int id = Potion.getIdFromPotion(p);
            if (id < 0 || id > 255) continue;
            int icon = -1;
            try { if (p.hasStatusIcon()) icon = p.getStatusIconIndex(); } catch (Throwable t) { /* client-only: none */ }
            out.add(id + "\t" + rl + "\t" + p.getName() + "\t" + p.getLiquidColor() + "\t" + (p.isBadEffect() ? 1 : 0) + "\t"
                    + (p.isBeneficial() ? 1 : 0) + "\t" + (p.isInstant() ? 1 : 0) + "\t" + icon);
        }
        if (!out.isEmpty()) Host.log(0, "forge: " + out.size() + " potion(s) of the mods are the engine's effects");
        return out.toArray(new String[0]);
    }

    /** Potion.isReady */
    static boolean ready(int id, int duration, int amplifier) {
        Potion p = Potion.getPotionById(id);
        try { return p != null && p.isReady(duration, amplifier); }
        catch (Throwable t) { failed(p + ".isReady", t); return false; }
    }

    /** Potion.performEffect on the entity (PotionEffect.onUpdate, when isReady) */
    static void perform(int id, int dim, boolean remote, int entity, int amplifier) {
        Potion p = Potion.getPotionById(id);
        World w = Peers.world(dim, remote);
        Entity e = w == null ? null : Peers.view(w, entity);
        if (p == null || !(e instanceof EntityLivingBase)) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(!remote);
        Peers.enter();
        try { p.performEffect((EntityLivingBase) e, amplifier); }
        catch (Throwable t) { failed(p + ".performEffect", t); }
        finally {
            if (e instanceof net.minecraft.entity.player.EntityPlayer) ((net.minecraft.entity.player.EntityPlayer) e).inventory.sc_flush();
            e.sc_push();
            Peers.exit();
            Host.setLogicalServer(saved);
        }
    }

    /** Potion.applyAttributesModifiersToEntity / removeAttributesModifiersFromEntity: on the Java object's map (what
     *  its own code reads) and on the engine's attributes (what moves and hurts it) */
    static void attributes(int id, int dim, int entity, int amplifier, boolean apply) {
        Potion p = Potion.getPotionById(id);
        World w = Peers.world(dim, false);
        Entity e = w == null ? null : Peers.view(w, entity);
        if (p == null || !(e instanceof EntityLivingBase)) return;
        EntityLivingBase l = (EntityLivingBase) e;
        try {
            if (apply) p.applyAttributesModifiersToEntity(l, l.getAttributeMap(), amplifier);
            else p.removeAttributesModifiersFromEntity(l, l.getAttributeMap(), amplifier);
            for (java.util.Map.Entry<IAttribute, AttributeModifier> m : p.getAttributeModifierMap().entrySet()) {
                AttributeModifier mod = m.getValue();
                double amount = p.getAttributeModifierAmount(amplifier, mod);
                SimNative.attrModifier(dim, false, entity, m.getKey().getName(), mod.getID().getMostSignificantBits(),
                                       mod.getID().getLeastSignificantBits(), p.getName() + " " + amplifier, amount,
                                       mod.getOperation(), apply);
            }
        } catch (Throwable t) { failed(p + "'s attribute modifiers", t); }
    }

    /** GuiIngameForge's renderHUDEffect / InventoryEffectRenderer's renderInventoryEffect, recorded (GuiOps) */
    static Object[] draw(int id, int duration, int amplifier, boolean ambient, int x, int y, float alpha, boolean inventory) {
        Potion p = Potion.getPotionById(id);
        if (p == null) return null;
        PotionEffect effect = new PotionEffect(p, duration, amplifier, ambient, true);
        net.minecraft.client.Minecraft mc = net.minecraft.client.Minecraft.getMinecraft();
        GuiOps.sc_begin();
        try {
            if (inventory) {
                net.minecraft.client.gui.Gui gui = mc.currentScreen != null ? mc.currentScreen : new net.minecraft.client.gui.Gui();
                p.renderInventoryEffect(effect, gui, x, y, 0.0F);
            } else {
                net.minecraft.client.gui.Gui gui = mc.ingameGUI != null ? mc.ingameGUI : new net.minecraft.client.gui.Gui();
                p.renderHUDEffect(effect, gui, x, y, 0.0F, alpha);
            }
        } catch (Throwable t) {
            failed(p + (inventory ? ".renderInventoryEffect" : ".renderHUDEffect"), t);
        }
        return GuiOps.sc_end();
    }
}
