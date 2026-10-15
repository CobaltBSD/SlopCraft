/* EngineAttributes - a living thing's attribute map, whose instances are the engine's (src/entity_living.c,
 * ModifiableAttributeInstance there) for the twelve attributes vanilla's SharedMonsterAttributes and its mobs have.
 *
 * Vanilla's AttributeMap is real bytecode here, and before this every living view had one of its own, filled by the
 * vanilla classes' applyEntityAttributes and never seen by the engine: a mod's player.getEntityAttribute(
 * MOVEMENT_SPEED).applyModifier(...) changed a number nothing moved by, and reading ATTACK_DAMAGE or LUCK gave the
 * constructor's base value, not what the engine's potions, equipment and commands had made of it. Now, once the
 * Java object is bound to an engine entity, an instance of one of those attributes reads the engine's base value,
 * its value (getAttributeValue: the engine's computeValue, the equipment's modifiers included, as vanilla's map has
 * them applied) and its modifiers, and setBaseValue, applyModifier and removeModifier change the engine's - which
 * the server's tracker then sends as SPacketEntityProperties, as vanilla's dirty instances are sent. An attribute the
 * engine does not have (a mod's own, Forge's swim speed), or one the engine has not registered
 * for this entity, and every instance of an object not bound yet (a mob being constructed), is vanilla's own
 * instance over the Java map, as before. */
package slopcraft.forge;

import java.util.ArrayList;
import java.util.Collection;
import java.util.List;
import java.util.UUID;

import net.minecraft.entity.EntityLivingBase;
import net.minecraft.entity.ai.attributes.AbstractAttributeMap;
import net.minecraft.entity.ai.attributes.AttributeMap;
import net.minecraft.entity.ai.attributes.AttributeModifier;
import net.minecraft.entity.ai.attributes.IAttribute;
import net.minecraft.entity.ai.attributes.IAttributeInstance;
import net.minecraft.entity.ai.attributes.ModifiableAttributeInstance;

public final class EngineAttributes {
    private EngineAttributes() {}

    /** the attributes the engine keeps (entity_living.c ATTRS), by IAttribute.getName */
    private static final java.util.Set<String> ENGINE = new java.util.HashSet<>(java.util.Arrays.asList(
        "generic.maxHealth", "generic.followRange", "generic.knockbackResistance", "generic.movementSpeed",
        "generic.flyingSpeed", "generic.attackDamage", "generic.attackSpeed", "generic.armor", "generic.armorToughness",
        "generic.luck", "zombie.spawnReinforcements", "horse.jumpStrength",
        "generic.reachDistance"));   // [fgmisc] Forge's EntityPlayer.REACH_DISTANCE: the engine's reach checks read it

    /** vanilla's AttributeMap, whose instances are Instance */
    public static final class Map extends AttributeMap {
        private final EntityLivingBase owner;
        public Map(EntityLivingBase owner) { this.owner = owner; }
        @Override protected IAttributeInstance createInstance(IAttribute attribute) { return new Instance(this, attribute, owner); }
    }

    /** ModifiableAttributeInstance over the engine's instance, where the engine has one */
    public static final class Instance extends ModifiableAttributeInstance {
        private final EntityLivingBase owner;
        private final String name;
        private final boolean known;

        Instance(AbstractAttributeMap map, IAttribute attribute, EntityLivingBase owner) {
            super(map, attribute);
            this.owner = owner;
            this.name = attribute.getName();
            this.known = ENGINE.contains(this.name);
        }

        private boolean engine() { return known && owner != null && owner.sc_bound && owner.world != null; }

        /** the engine's answer of op, NaN where it has none */
        private double ask(int op, double value) { return engine() ? Engine.attribute(owner, name, op, value) : Double.NaN; }

        @Override public double getBaseValue() {
            double v = ask(Engine.ATTR_BASE, 0.0D);
            return Double.isNaN(v) ? super.getBaseValue() : v;
        }

        @Override public void setBaseValue(double baseValue) {
            if (Double.isNaN(ask(Engine.ATTR_SET_BASE, baseValue))) super.setBaseValue(baseValue);
        }

        @Override public double getAttributeValue() {
            double v = ask(Engine.ATTR_VALUE, 0.0D);
            return Double.isNaN(v) ? super.getAttributeValue() : v;
        }

        /** the engine's modifiers of this instance, or null when the Java instance is the one that has them */
        private List<AttributeModifier> engineModifiers() {
            if (!engine() || Double.isNaN(ask(Engine.ATTR_BASE, 0.0D))) return null;
            String[] rows = Engine.attributeModifiers(owner, name);
            if (rows == null) return null;
            List<AttributeModifier> out = new ArrayList<>(rows.length);
            for (String r : rows) {
                String[] f = r.split(" ", 6);
                if (f.length < 5) continue;
                try {
                    AttributeModifier m = new AttributeModifier(new UUID(Long.parseLong(f[0]), Long.parseLong(f[1])),
                        f.length > 5 ? f[5] : "", Double.longBitsToDouble(Long.parseLong(f[2])), Integer.parseInt(f[3]));
                    out.add(m.setSaved(!"0".equals(f[4])));
                } catch (RuntimeException e) { /* a malformed row: left out */ }
            }
            return out;
        }

        @Override public Collection<AttributeModifier> getModifiersByOperation(int operation) {
            List<AttributeModifier> all = engineModifiers();
            if (all == null) return super.getModifiersByOperation(operation);
            java.util.Set<AttributeModifier> out = new java.util.HashSet<>();
            for (AttributeModifier m : all) if (m.getOperation() == operation) out.add(m);
            return out;
        }

        @Override public Collection<AttributeModifier> getModifiers() {
            List<AttributeModifier> all = engineModifiers();
            return all == null ? super.getModifiers() : new java.util.HashSet<>(all);
        }

        @Override public AttributeModifier getModifier(UUID uuid) {
            List<AttributeModifier> all = engineModifiers();
            if (all == null) return super.getModifier(uuid);
            for (AttributeModifier m : all) if (m.getID().equals(uuid)) return m;
            return null;
        }

        @Override public boolean hasModifier(AttributeModifier modifier) {
            if (engineModifiers() == null) return super.hasModifier(modifier);
            return modifier != null && getModifier(modifier.getID()) != null;
        }

        /** vanilla's: a modifier of a UUID already applied is an IllegalArgumentException */
        @Override public void applyModifier(AttributeModifier modifier) {
            if (engineModifiers() == null) { super.applyModifier(modifier); return; }
            if (getModifier(modifier.getID()) != null) throw new IllegalArgumentException("Modifier is already applied on this attribute!");
            if (!Engine.attributeModifier(owner, name, true, modifier.getID(), modifier.getName(), modifier.getAmount(),
                                          modifier.getOperation(), modifier.isSaved()))
                super.applyModifier(modifier);
        }

        @Override public void removeModifier(AttributeModifier modifier) {
            if (engineModifiers() == null) { super.removeModifier(modifier); return; }
            if (modifier != null) Engine.attributeModifier(owner, name, false, modifier.getID(), "", 0.0D, 0, false);
        }

        @Override public void removeModifier(UUID uuid) {
            AttributeModifier m = getModifier(uuid);
            if (m != null) removeModifier(m);
        }

        @Override public void removeAllModifiers() {
            Collection<AttributeModifier> all = getModifiers();
            if (all != null) for (AttributeModifier m : new ArrayList<>(all)) removeModifier(m);
        }
    }
}
