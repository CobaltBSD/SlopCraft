/* Villagers - Forge's VillagerRegistry as the engine's villagers see it (src/mobs_passive2.c VillagerModHooks).
 *
 * The engine runs every villager: its AI, its career, its trading window and its vanilla trades. What Forge adds is
 * this layer's: the professions a mod registers (past vanilla's six, in the registry's order, so a villager's
 * profession number is Forge's), their careers, names and skins, and the trades - a mod profession's own, and those a
 * mod adds to one of vanilla's careers (VillagerCareer.addTrade). When a villager reaches a career level, the engine
 * makes vanilla's trades for it and then asks here for the mods', which run as the mods' own ITradeList code over the
 * villager's view and the villager's own Random (EngineRandom: the engine's stream, continued and handed back), so the
 * trades come in Forge's order from Forge's draws. */
package slopcraft.forge;

import java.util.List;

import net.minecraft.entity.Entity;
import net.minecraft.entity.IMerchant;
import net.minecraft.entity.passive.EntityVillager;
import net.minecraft.village.MerchantRecipe;
import net.minecraft.village.MerchantRecipeList;
import net.minecraft.world.World;
import net.minecraftforge.fml.common.registry.ForgeRegistries;
import net.minecraftforge.fml.common.registry.VillagerRegistry;
import net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerCareer;
import net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerProfession;

public final class Villagers {
    private Villagers() {}

    /** the professions, by Forge's numeric id: "id\tregistry name\tskin\tzombie skin\tcareer,career,..." each */
    static void push() {
        List<String> rows = new java.util.ArrayList<>();
        for (VillagerProfession p : ForgeRegistries.VILLAGER_PROFESSIONS.getValuesCollection()) {
            int id = VillagerRegistry.getId(p);
            if (id < 0 || p.getRegistryName() == null || EngineThings.isProxy(p)) continue;   // a Lua mod's: the engine's
            StringBuilder careers = new StringBuilder();
            for (int c = 0; ; c++) {
                VillagerCareer career = careerAt(p, c);
                if (career == null) break;
                if (c > 0) careers.append(',');
                careers.append(career.getName());
            }
            rows.add(id + "\t" + p.getRegistryName() + "\t" + p.getSkin() + "\t" + p.getZombieSkin() + "\t" + careers);
        }
        Engine.nVillagerProfessions(rows.toArray(new String[0]));
        if (rows.size() > 6) Host.log(0, "forge: " + (rows.size() - 6) + " villager profession(s) of the mods");
    }

    private static java.util.Set<Object> vanilla;

    /** the trades Forge's own vanilla careers start with (VillagerRegistry.VanillaTrades): the engine makes those itself,
     *  so only what a mod added after them is run here (a mod's are other objects, even of vanilla's trade classes) */
    private static synchronized java.util.Set<Object> vanillaTrades() {
        if (vanilla != null) return vanilla;
        java.util.Set<Object> set = java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<>());
        try {
            Class<?> c = Class.forName("net.minecraftforge.fml.common.registry.VillagerRegistry$VanillaTrades");
            java.lang.reflect.Field f = c.getDeclaredField("trades");
            f.setAccessible(true);
            for (EntityVillager.ITradeList[][][] a : (EntityVillager.ITradeList[][][][]) f.get(null))
                for (EntityVillager.ITradeList[][] b : a)
                    for (EntityVillager.ITradeList[] l : b)
                        for (EntityVillager.ITradeList t : l) set.add(t);
        } catch (ReflectiveOperationException e) {
            Host.log(1, "forge: Forge's vanilla trade lists: " + e);
        }
        return vanilla = set;
    }

    /** the career at index c, or null past the last (VillagerProfession.getCareer wraps instead of failing) */
    @SuppressWarnings("unchecked")
    private static VillagerCareer careerAt(VillagerProfession p, int c) {
        try {
            java.lang.reflect.Field f = VillagerProfession.class.getDeclaredField("careers");
            f.setAccessible(true);
            List<VillagerCareer> l = (List<VillagerCareer>) f.get(p);
            return c < l.size() ? l.get(c) : null;
        } catch (ReflectiveOperationException e) {
            return null;
        }
    }

    /** java.util.Random over the engine's own stream: seeded with its raw state, which it hands back */
    static final class EngineRandom extends java.util.Random {
        long state;
        EngineRandom(long state) { super(0L); this.state = state; }
        @Override protected int next(int bits) {
            state = (state * 0x5DEECE66DL + 0xBL) & ((1L << 48) - 1);
            return (int) (state >>> (48 - bits));
        }
    }

    /** EntityVillager.populateBuyingList's mod trades for (profession, career 1.., level 1..): each ITradeList of
     *  that level of Forge's career list that a mod gave it, run with the villager's view as the merchant; the
     *  recipes go to the engine's villager. Returns the Random's state after them. */
    public static long trades(int dim, int entityId, int profession, int career, int level, long seed) {
        VillagerProfession p = VillagerRegistry.getById(profession);
        VillagerCareer c = p == null ? null : careerAt(p, career - 1);
        List<EntityVillager.ITradeList> trades = c == null ? null : c.getTrades(level - 1);
        if (trades == null || trades.isEmpty()) return seed;
        java.util.Set<Object> vanilla = vanillaTrades();
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        EngineRandom r = new EngineRandom(seed);
        try {
            World w = Peers.world(dim, false);
            Entity e = w == null ? null : Peers.view(w, entityId);
            if (!(e instanceof IMerchant)) return seed;
            MerchantRecipeList list = new MerchantRecipeList();
            for (EntityVillager.ITradeList t : trades) {
                if (vanilla.contains(t)) continue;           // the engine made those already, from the same Random
                try { t.addMerchantRecipe((IMerchant) e, list, r); }
                catch (Throwable ex) { Host.log(1, "forge: a villager trade of " + p.getRegistryName() + " failed: " + ex); Host.logThrowable(ex); }
            }
            for (MerchantRecipe m : list) {
                Engine.nVillagerTrade(dim, entityId, Bridge.stackToNbt(m.getItemToBuy()), Bridge.stackToNbt(m.getSecondItemToBuy()),
                                      Bridge.stackToNbt(m.getItemToSell()), m.getToolUses(), m.getMaxTradeUses(), m.getRewardsExp());
            }
            return r.state;
        } finally {
            Host.setLogicalServer(saved);
        }
    }
}
