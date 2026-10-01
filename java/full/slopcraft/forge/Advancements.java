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
    private static final List<ModCriterion> MOD_CRITERIA = new ArrayList<>();

    /** the engine's advancements as vanilla's objects, made once (parents first) */
    static synchronized Map<ResourceLocation, Advancement> all() {
        if (byId != null) return byId;
        byId = new LinkedHashMap<>();
        String[] recs = SimNative.advancements();
        if (recs == null) return byId;
        // id \t parent \t criterion,criterion \t group;group (criteria names joined by ,)
        Map<String, String[]> pending = new LinkedHashMap<>();
        for (String r : recs) {
            if (r.startsWith("C\t")) {
                String[] f = r.split("\t", 5);
                if (f.length == 5) MOD_CRITERIA.add(new ModCriterion(f[1], f[2], f[3], f[4]));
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

    /* ---- NetHandlerPlayClient.getAdvancementManager: the client's side, which the server's packets keep (the engine's
     * client progress, src/net_client.c handle_advancement_info) */
    private static net.minecraft.advancements.AdvancementList clientList;

    /** ClientAdvancementManager.getAdvancementList: the advancements (the client loads the same files) */
    public static synchronized net.minecraft.advancements.AdvancementList clientList() {
        if (clientList == null) clientList = new ClientList();
        return clientList;
    }

    static final class ClientList extends net.minecraft.advancements.AdvancementList {
        @Override public Advancement getAdvancement(ResourceLocation id) { return id == null ? null : all().get(id); }
        @Override public Iterable<Advancement> getAdvancements() { return all().values(); }
        @Override public Iterable<Advancement> getRoots() {
            List<Advancement> roots = new ArrayList<>();
            for (Advancement a : all().values()) if (a.getParent() == null) roots.add(a);
            return roots;
        }
    }

    /** ClientAdvancementManager.advancementToProgress, as the client's progress stands now: every advancement the
     *  client has made progress on, with the criteria it has */
    public static void clientProgress(Map<Advancement, AdvancementProgress> out) {
        out.clear();
        for (Advancement a : all().values()) {
            String[] done = SimNative.advDone(-1, a.getId().toString());
            if (done == null || done.length == 0) continue;
            AdvancementProgress pr = new AdvancementProgress();
            pr.update(a.getCriteria(), a.getRequirements());
            for (String c : done) pr.grantCriterion(c);
            out.put(a, pr);
        }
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
