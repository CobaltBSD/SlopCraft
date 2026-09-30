/* Damage - vanilla's DamageSource for one of the engine's (src/entity.h DamageSource): its name is vanilla's damageType,
 * so a damage of no entity is the DamageSource constant of that name (DamageSource.IN_FIRE, .FALL ...), and one with
 * entities is what vanilla's cause*Damage makes - an EntityDamageSource of the true source, or an indirect one when
 * the immediate entity is another (an arrow and its shooter) - with the engine's flags set on it. */
package slopcraft.forge;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.HashMap;
import java.util.Map;

import net.minecraft.entity.Entity;
import net.minecraft.util.DamageSource;
import net.minecraft.util.EntityDamageSource;
import net.minecraft.util.EntityDamageSourceIndirect;

public final class Damage {
    private Damage() {}

    /* src/entity.h: DS_PROJECTILE 1, DS_FIRE 2, DS_EXPLOSION 4, DS_MAGIC 8, DS_UNBLOCKABLE 16, DS_ABSOLUTE 32,
     * DS_CREATIVE 64, DS_DIFFICULTY_SCALED 128, DS_THORNS 256 */
    private static final Map<String, DamageSource> NAMED = new HashMap<>();
    static {
        for (Field f : DamageSource.class.getFields()) {
            if (!Modifier.isStatic(f.getModifiers()) || f.getType() != DamageSource.class) continue;
            try { DamageSource d = (DamageSource) f.get(null); if (d != null) NAMED.put(d.getDamageType(), d); }
            catch (IllegalAccessException ignored) { /* not one */ }
        }
    }

    public static DamageSource of(String type, Entity immediate, Entity source, int flags) {
        if (source == null && immediate == null) {
            DamageSource d = NAMED.get(type);
            if (d != null) return d;
        }
        DamageSource d = source == null && immediate == null ? new DamageSource(type)
                        : immediate != null && source != null && immediate != source ? new EntityDamageSourceIndirect(type, immediate, source)
                        : new EntityDamageSource(type, source != null ? source : immediate);
        if ((flags & 1) != 0) d.setProjectile();
        if ((flags & 4) != 0) d.setExplosion();
        if ((flags & 8) != 0) d.setMagicDamage();
        if ((flags & 128) != 0) d.setDifficultyScaled();
        if ((flags & 2) != 0) call(d, "func_76361_j", "setFireDamage");
        if ((flags & 16) != 0) call(d, "func_76348_h", "setDamageBypassesArmor");
        if ((flags & 32) != 0) call(d, "func_151518_m", "setDamageIsAbsolute");
        if ((flags & 64) != 0) call(d, "func_76359_i", "setDamageAllowedInCreativeMode");
        if ((flags & 256) != 0 && d instanceof EntityDamageSource) ((EntityDamageSource) d).setIsThornsDamage();
        return d;
    }

    private static void call(DamageSource d, String srg, String mcp) {
        for (String n : new String[] {srg, mcp}) {
            try { Method m = DamageSource.class.getDeclaredMethod(n); m.setAccessible(true); m.invoke(d); return; }
            catch (ReflectiveOperationException ignored) { /* the other name */ }
        }
    }
}
