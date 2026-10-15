/* Advancements - the engine's advancements (src/advancements.c, a Forge mod's own among them: they load from its
 * jar) as a mod's code sees them.
 *
 *   WorldServer.getAdvancementManager()  an AdvancementManager whose advancements are the engine's, as vanilla's
 *                                        Advancement objects (id, parent, criteria, requirements)
 *   EntityPlayerMP.getAdvancements()     a PlayerAdvancements over the engine's progress of that player: getProgress
 *                                        answers from it, grantCriterion grants in it (and the engine then does
 *                                        what vanilla does: rewards, the toast, the chat line, the packet)
 *   a mod's own trigger                  a criterion whose trigger is the mod's (Twilight Forest's has_advancement,
 *                                        make_tf_portal, ...) is given to that ICriterionTrigger as vanilla's
 *                                        PlayerAdvancements.registerListeners gives it, with the conditions the
 *                                        trigger's deserializeInstance reads from the file; the trigger's own code
 *                                        grants it when it fires
 *   AdvancementEvent                     posted when the engine says a player completed an advancement */
package slopcraft.forge;

import net.minecraft.advancements.Advancement;
import net.minecraft.advancements.AdvancementManager;
import net.minecraft.advancements.AdvancementProgress;
import net.minecraft.advancements.AdvancementRewards;
import net.minecraft.advancements.CriteriaTriggers;
import net.minecraft.advancements.Criterion;
import net.minecraft.advancements.ICriterionInstance;
import net.minecraft.advancements.ICriterionTrigger;
import net.minecraft.advancements.PlayerAdvancements;
import net.minecraft.entity.player.EntityPlayerMP;
import net.minecraft.util.ResourceLocation;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

public final class Advancements {
    private Advancements() {}

    /** one mod criterion: the advancement, its name, the trigger's id and its conditions */
    private static final class ModCriterion {
        final String adv, name, trigger, conditions;
        ModCriterion(String adv, String name, String trigger, String conditions) {
            this.adv = adv; this.name = name; this.trigger = trigger; this.conditions = conditions;
        }
    }

    private static Map<ResourceLocation, Advancement> byId;

    /* ---- loading: a mod advancement's Forge "conditions" (ForgeHooks.loadAdvancements) */
    private static final java.util.Set<String> FACTORIES_LOADED = new java.util.HashSet<>();

    /** 1 when the conditions are met, 0 when not (the advancement is left out), -1 when they cannot be read (left
     *  out, with Forge's error); the mod's advancements/_factories.json is read first, as ForgeHooks does */
    static int conditions(String modid, String json) {
        try {
            if (FACTORIES_LOADED.add(modid)) {
                net.minecraftforge.fml.common.ModContainer mc = net.minecraftforge.fml.common.Loader.instance().getIndexedModList().get(modid);
                if (mc != null) net.minecraftforge.common.crafting.CraftingHelper.loadFactories(mc, "assets/" + modid + "/advancements",
                                                                                               net.minecraftforge.common.crafting.CraftingHelper.CONDITIONS);
            }
            com.google.gson.JsonArray a = new com.google.gson.JsonParser().parse(json).getAsJsonArray();
            return net.minecraftforge.common.crafting.CraftingHelper.processConditions(a, new net.minecraftforge.common.crafting.JsonContext(modid)) ? 1 : 0;
        } catch (Throwable t) {
            Host.log(1, "forge: an advancement's conditions of " + modid + ": " + t);
            return -1;
        }
    }
    private static final List<ModCriterion> MOD_CRITERIA = new ArrayList<>();

    /** the engine's advancements as vanilla's objects, made once (parents first) */
    static synchronized Map<ResourceLocation, Advancement> all() {
        if (byId != null) return byId;
        byId = parse(SimNative.advancements(), MOD_CRITERIA);
        return byId;
    }

    /** vanilla's objects for a list of the engine's records (parents first); the mods' criteria into mods when given */
    private static Map<ResourceLocation, Advancement> parse(String[] recs, List<ModCriterion> mods) {
        Map<ResourceLocation, Advancement> byId = new LinkedHashMap<>();
        if (recs == null) return byId;
        // id \t parent \t criterion,criterion \t group;group (criteria names joined by ,)
        Map<String, String[]> pending = new LinkedHashMap<>();
        for (String r : recs) {
            if (r.startsWith("C\t")) {
                String[] f = r.split("\t", 5);
                if (f.length == 5 && mods != null) mods.add(new ModCriterion(f[1], f[2], f[3], f[4]));
                continue;
            }
            String[] f = r.split("\t", -1);
            if (f.length >= 4) pending.put(f[0], f);
        }
        for (int pass = 0; pass < 64 && !pending.isEmpty(); pass++) {
            java.util.Iterator<Map.Entry<String, String[]>> it = pending.entrySet().iterator();
            while (it.hasNext()) {
                String[] f = it.next().getValue();
                Advancement parent = null;
                if (!f[1].isEmpty()) {
                    parent = byId.get(new ResourceLocation(f[1]));
                    if (parent == null) continue;
                }
                Map<String, Criterion> crit = new LinkedHashMap<>();
                for (String c : f[2].split(",")) if (!c.isEmpty()) crit.put(c, new Criterion());
                String[] groups = f[3].isEmpty() ? new String[0] : f[3].split(";");
                String[][] req = new String[groups.length][];
                for (int i = 0; i < groups.length; i++) req[i] = groups[i].split(",");
                ResourceLocation id = new ResourceLocation(f[0]);
                Advancement a = new Advancement(id, parent, null, AdvancementRewards.EMPTY, crit, req);
                if (parent != null) parent.addChild(a);
                byId.put(id, a);
                it.remove();
            }
        }
        return byId;
    }

    /** the engine made its list again - a world's own advancements when a world opens, /reload
     *  (src/advancements.c g_adv_reloaded_hook): vanilla's objects are made afresh on their next use, and every
     *  player's listeners on the mods' own triggers are registered again against them, as PlayerAdvancements.reload
     *  disposes of its listeners and registers them anew */
    @SuppressWarnings({"unchecked", "rawtypes"})
    static synchronized void reloaded() {
        for (Progress p : PLAYERS.values())
            for (ICriterionTrigger t : CriteriaTriggers.getAll()) t.removeAllListeners(p);
        byId = null;
        MOD_CRITERIA.clear();
        for (Progress p : PLAYERS.values()) p.listen();
    }

    /* ---- the client's: ClientAdvancementManager (NetHandlerPlayClient.getAdvancementManager) */
    private static net.minecraft.client.multiplayer.ClientAdvancementManager client;

    public static synchronized net.minecraft.client.multiplayer.ClientAdvancementManager client() {
        if (client == null) client = new net.minecraft.client.multiplayer.ClientAdvancementManager(net.minecraft.client.Minecraft.getMinecraft());
        return client;
    }

    /* the client's own list as the engine's client has it (built from SPacketAdvancementInfo, src/advancements.c),
     * made again whenever that list changes - never the server's list, which another thread owns */
    private static Map<ResourceLocation, Advancement> clientById = new LinkedHashMap<>();
    private static int clientGeneration = Integer.MIN_VALUE;

    static synchronized Map<ResourceLocation, Advancement> clientAll() {
        int g = SimNative.clientAdvGeneration();
        if (g != clientGeneration) {
            clientGeneration = g;
            clientById = parse(SimNative.clientAdvancements(), null);
        }
        return clientById;
    }

    /** ClientAdvancementManager's list: the client's advancements (AdvancementList.loadAdvancements), loaded again
     *  after the server's packets changed them */
    private static int filledGeneration = Integer.MIN_VALUE;
    public static synchronized void fillClientList(net.minecraft.advancements.AdvancementList list) {
        Map<ResourceLocation, Advancement> all = clientAll();
        if (filledGeneration == clientGeneration && list.getAdvancements().iterator().hasNext()) return;
        filledGeneration = clientGeneration;
        list.clear();
        Map<ResourceLocation, Advancement.Builder> builders = new LinkedHashMap<>();
        for (Advancement a : all.values()) builders.put(a.getId(), a.copy());
        list.loadAdvancements(builders);
    }

    /** ClientAdvancementManager.advancementToProgress: each advancement's progress as the engine's client has it */
    public static Map<Advancement, AdvancementProgress> clientProgress() {
        return new java.util.AbstractMap<Advancement, AdvancementProgress>() {
            @Override public AdvancementProgress get(Object key) {
                if (!(key instanceof Advancement)) return null;
                Advancement a = (Advancement) key;
                String[] done = SimNative.advDone(-1, a.getId().toString());
                if (done == null || done.length == 0) return null;
                AdvancementProgress pr = new AdvancementProgress();
                pr.update(a.getCriteria(), a.getRequirements());
                for (String c : done) pr.grantCriterion(c);
                return pr;
            }
            @Override public boolean containsKey(Object key) { return get(key) != null; }
            @Override public java.util.Set<Map.Entry<Advancement, AdvancementProgress>> entrySet() {
                java.util.Set<Map.Entry<Advancement, AdvancementProgress>> s = new java.util.LinkedHashSet<>();
                for (Advancement a : clientAll().values()) {
                    AdvancementProgress p = get(a);
                    if (p != null) s.add(new java.util.AbstractMap.SimpleImmutableEntry<>(a, p));
                }
                return s;
            }
        };
    }

    /* ---- WorldServer.getAdvancementManager */
    private static AdvancementManager manager;

    public static synchronized AdvancementManager manager() {
        if (manager == null) manager = Reflect.allocate(Manager.class);
        return manager;
    }

    public static class Manager extends AdvancementManager {
        public Manager() { super(null); }
        @Override public void reload() {}
        @Override public boolean hasErrored() { return false; }
        @Override public Advancement getAdvancement(ResourceLocation id) { return id == null ? null : all().get(id); }
        @Override public Iterable<Advancement> getAdvancements() { return all().values(); }
    }

    /* ---- EntityPlayerMP.getAdvancements */
    private static final Map<Integer, Progress> PLAYERS = new HashMap<>();

    public static synchronized PlayerAdvancements of(EntityPlayerMP p) {
        Progress a = PLAYERS.get(p.sc_id);
        if (a == null || a.player != p) {
            a = Reflect.allocate(Progress.class);
            a.player = p;
            PLAYERS.put(p.sc_id, a);
            a.listen();
        }
        return a;
    }

    public static class Progress extends PlayerAdvancements {
        EntityPlayerMP player;
        public Progress() { super(null, null, null); }

        /** vanilla's registerListeners, for the criteria whose triggers are a mod's */
        @SuppressWarnings({"unchecked", "rawtypes"})
        void listen() {
            Map<ResourceLocation, Advancement> all = all();
            com.google.gson.Gson gson = new com.google.gson.Gson();
            com.google.gson.JsonDeserializationContext ctx = new com.google.gson.JsonDeserializationContext() {
                @Override public <T> T deserialize(com.google.gson.JsonElement json, java.lang.reflect.Type typeOfT) { return gson.fromJson(json, typeOfT); }
            };
            for (ModCriterion c : MOD_CRITERIA) {
                Advancement a = all.get(new ResourceLocation(c.adv));
                ICriterionTrigger t = CriteriaTriggers.get(new ResourceLocation(c.trigger));
                if (a == null || t == null) continue;
                try {
                    com.google.gson.JsonObject json = new com.google.gson.JsonParser().parse(c.conditions).getAsJsonObject();
                    ICriterionInstance inst = t.deserializeInstance(json, ctx);
                    t.addListener(this, new ICriterionTrigger.Listener(inst, a, c.name));
                } catch (Throwable e) {
                    Host.log(1, "forge: advancement " + c.adv + " criterion " + c.name + " (" + c.trigger + "): " + e);
                }
            }
        }

        @Override public void setPlayer(EntityPlayerMP p) {}
        @Override public void dispose() {}
        @Override public void reload() {}
        @Override public void save() {}
        @Override public void flushDirty(EntityPlayerMP p) {}
        @Override public void setSelectedTab(Advancement a) {}

        @Override public boolean grantCriterion(Advancement a, String criterion) {
            if (a == null || criterion == null || !player.sc_bound) return false;
            return SimNative.advGrant(player.sc_id, a.getId().toString(), criterion, true);
        }

        @Override public boolean revokeCriterion(Advancement a, String criterion) {
            if (a == null || criterion == null || !player.sc_bound) return false;
            return SimNative.advGrant(player.sc_id, a.getId().toString(), criterion, false);
        }

        @Override public AdvancementProgress getProgress(Advancement a) {
            AdvancementProgress pr = new AdvancementProgress();
            if (a == null) return pr;
            pr.update(a.getCriteria(), a.getRequirements());
            String[] done = player.sc_bound ? SimNative.advDone(player.sc_id, a.getId().toString()) : null;
            for (int i = 0; done != null && i < done.length; i++) pr.grantCriterion(done[i]);
            return pr;
        }
    }

    /** the engine: a player completed an advancement (src/advancements.c g_adv_completed_hook) */
    static void completed(int playerId, int dim, String id) {
        Advancement a = all().get(new ResourceLocation(id));
        if (a == null) return;
        net.minecraft.entity.player.EntityPlayer p = Peers.player(Peers.world(dim, false), playerId);
        if (p == null) return;
        boolean saved = Host.logicalServer();
        Host.setLogicalServer(true);
        Peers.enter();
        try {
            net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(new net.minecraftforge.event.entity.player.AdvancementEvent(p, a));
        } catch (Throwable t) {
            Host.log(1, "forge: AdvancementEvent for " + id + ": " + t);
            Host.logThrowable(t);
        } finally {
            Peers.exit();
            Host.setLogicalServer(saved);
        }
    }
}
