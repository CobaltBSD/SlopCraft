/* SimNative - the engine calls slopcraft.forge.Sim makes (src/forge/forge_sim.inc registers them). */
package slopcraft.forge;

final class SimNative {
    private SimNative() {}

    /** the entity types of a mod whose Java simulates them (Registrar) */
    static native void entitySim(String mod, String name, int flags);
    /** after a sim's tick or any call into it: what its Java changed (Sim.push's layout) */
    static native void push(int dim, boolean remote, int id, double[] v, String customName);
    /** the engine's base tick of an entity (Entity.onEntityUpdate; EntityLivingBase's when living) */
    static native void baseUpdate(int dim, int id, boolean living);
    /** the engine's damage: direct = the engine's own attackEntityFrom (a sim's super), not the entity's */
    static native boolean damage(int dim, boolean remote, int id, String type, int immediate, int source, int flags, float amount,
                                 boolean direct);
    /** the engine's part of a sim's death (Forge's LivingDeathEvent, the killer's credit, the scoreboard); false
     *  when a handler cancelled it */
    static native boolean death(int dim, int id, String type, int immediate, int source, int flags);
    /** 0 revenge target, 1 attacking player, 2 attack target: an entity id or -1 */
    static native int related(int dim, boolean remote, int id, int which);
    static native void setRelated(int dim, int id, int which, int other);
    static native double prop(int dim, boolean remote, int id, String key, boolean set, double value);
    static native String string(int dim, boolean remote, int id, String key);
    static native void setString(int dim, int id, String key, String value);
    static native void setUuid(int dim, int id, long most, long least);
    /** World.setEntityState: SPacketEntityStatus to the players tracking it */
    static native void status(int dim, int id, int state);
    /** a vanilla packet a mod's code sends to the players tracking an entity (EntityTracker.sendToTracking) */
    static native void sendPacket(int dim, int id, int packetId, byte[] data, boolean andSelf);
    /** the ids of the players the engine tracks an entity to */
    static native int[] trackingPlayers(int dim, int id);
    /** a vanilla packet to one of the server's players (its id), in the play protocol's own bytes */
    static native boolean sendTo(int player, int packetId, byte[] data);
    /** the parts of a multi-part entity: {x0, y0, z0, x1, y1, z1} per part (IEntityMultiPart.getParts) */
    static native void parts(int dim, boolean remote, int id, double[] boxes);
    /** a boss bar (BossInfoServer): op 0 make (returns its handle), 1 update, 2 add player, 3 remove player, 4 free */
    static native int bossBar(int op, int handle, int playerId, String name, float percent, int color, int overlay, int flags, boolean visible);
    /** PlayerInteractionManager.tryHarvestBlock */
    static native boolean harvest(int dim, int id, int x, int y, int z);
    /** the players' respawn point (EntityPlayer.setSpawnPoint / setSpawnChunk) */
    static native void spawnPoint(int dim, int id, int x, int y, int z, boolean forced, boolean clear, int spawnDim);
    /** the engine entity of a vanilla kind that a mod's unregistered subclass of it simulates (its handle) */
    static native void ownSim(int dim, int id, int handle);
    /** an engine entity made from a vanilla entity's compound (World.spawnEntity of vanilla's class a mod made) */
    static native int spawnNbt(int dim, byte[] nbt, int owner);
    /** a field of the engine world's info (raining, thundering, rain_time, thunder_time, clear_weather_time) */
    static native long worldInfo(int dim, boolean remote, String key, boolean set, long value);
    /** the local player's use of the item in hand starts (the engine's client counts it and sends the release) */
    static native void clientUse(int id, int dim, int hand);
    /** the engine's advancements: "id\tparent\tcriterion,...\tgroup;group" each, then "C\tid\tcriterion\ttrigger\tjson"
     *  for every criterion whose trigger is a mod's */
    static native String[] advancements();
    /** grant (or revoke) a criterion of a server player's; true when it changed */
    static native boolean advGrant(int player, String id, String criterion, boolean grant);
    /** GameRules.addGameRule / setOrCreateGameRule of a server World: the rule in the overworld's level.dat (type:
     *  GameRules.ValueType's ordinal) */
    static native void gameRuleSet(int dim, String name, String value, int type);
    /** a potion's attribute modifier on the engine's attribute of that name (slopcraft.forge.Potions) */
    static native void attrModifier(int dim, boolean remote, int id, String attribute, long most, long least, String name,
                                    double amount, int operation, boolean apply);
    /** the criteria of an advancement a server player has (player -1: the client's own progress) */
    static native String[] advDone(int player, String id);
    /** the client's own advancements (what SPacketAdvancementInfo sent), as advancements() writes them */
    static native String[] clientAdvancements();
    /** changes whenever the client's list does */
    static native int clientAdvGeneration();
}
