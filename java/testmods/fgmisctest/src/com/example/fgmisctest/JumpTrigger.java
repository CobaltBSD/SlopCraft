/* JumpTrigger - a mod's own advancement trigger ("fgmisctest:jumped"), written as mods write theirs against 1.12.2's
 * ICriterionTrigger: listeners kept per PlayerAdvancements, granted when the trigger fires for that player. */
package com.example.fgmisctest;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

import com.google.gson.JsonDeserializationContext;
import com.google.gson.JsonObject;
import net.minecraft.advancements.ICriterionTrigger;
import net.minecraft.advancements.PlayerAdvancements;
import net.minecraft.advancements.critereon.AbstractCriterionInstance;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.util.ResourceLocation;

public class JumpTrigger implements ICriterionTrigger<JumpTrigger.Instance> {
    private static final ResourceLocation ID = new ResourceLocation(FgMiscTest.MODID, "jumped");
    private final Map<PlayerAdvancements, Set<Listener<Instance>>> listeners = new HashMap<>();

    public static class Instance extends AbstractCriterionInstance {
        public Instance() { super(ID); }
    }

    @Override public ResourceLocation getId() { return ID; }

    @Override public void addListener(PlayerAdvancements adv, Listener<Instance> l) {
        listeners.computeIfAbsent(adv, k -> new HashSet<>()).add(l);
    }

    @Override public void removeListener(PlayerAdvancements adv, Listener<Instance> l) {
        Set<Listener<Instance>> s = listeners.get(adv);
        if (s != null) {
            s.remove(l);
            if (s.isEmpty()) listeners.remove(adv);
        }
    }

    @Override public void removeAllListeners(PlayerAdvancements adv) { listeners.remove(adv); }

    @Override public Instance deserializeInstance(JsonObject json, JsonDeserializationContext context) { return new Instance(); }

    public int listenerCount() {
        int n = 0;
        for (Set<Listener<Instance>> s : listeners.values()) n += s.size();
        return n;
    }

    public void trigger(EntityPlayerMP player) {
        Set<Listener<Instance>> s = listeners.get(player.getAdvancements());
        if (s == null) return;
        List<Listener<Instance>> l = new ArrayList<>(s);
        for (Listener<Instance> x : l) x.grantCriterion(player.getAdvancements());
    }
}
