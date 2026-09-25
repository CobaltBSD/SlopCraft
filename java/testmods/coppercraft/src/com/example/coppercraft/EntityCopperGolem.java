/* The mob. An EntityIronGolem subclass, which is how most Forge mobs of this shape are written: the AI and the
 * combat behaviour come from the parent and only the numbers change. */
package com.example.coppercraft;

import net.minecraft.entity.SharedMonsterAttributes;
import net.minecraft.entity.monster.EntityIronGolem;
import net.minecraft.world.World;

public class EntityCopperGolem extends EntityIronGolem {
    public EntityCopperGolem(World world) {
        super(world);
        this.setSize(1.4F, 2.7F);
    }

    @Override
    protected void applyEntityAttributes() {
        super.applyEntityAttributes();
        this.getEntityAttribute(SharedMonsterAttributes.MAX_HEALTH).setBaseValue(60.0D);
        this.getEntityAttribute(SharedMonsterAttributes.MOVEMENT_SPEED).setBaseValue(0.28D);
        this.getEntityAttribute(SharedMonsterAttributes.ATTACK_DAMAGE).setBaseValue(9.0D);
    }

    /* A copper golem rusts in the rain rather than drowning in it: one point every ten seconds, which is enough
     * to make the dimension's dry flats the place to keep one. */
    @Override
    public void onLivingUpdate() {
        super.onLivingUpdate();
        if (!this.world.isRemote && this.world.isRainingAt(this.getPosition()) && this.ticksExisted % 200 == 0) {
            this.attackEntityFrom(net.minecraft.util.DamageSource.GENERIC, 1.0F);
        }
    }
}
