/* PlayerStats - EntityPlayerMP.getStatFile: vanilla's StatisticsManagerServer of a player the server serves, over
 * the engine's table of that player (src/stats.c), which loads and saves <world>/stats/<uuid>.json and sends
 * SPacketStatistics itself. readStat is the engine's value, and increaseStat / unlockAchievement change it, so
 * what a mod counts (IndustrialCraft's achievement predicates read the file) is what the engine's statistics
 * screen, its scoreboard criteria and its saves see. */
package slopcraft.forge;

import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.stats.StatBase;

public final class PlayerStats extends net.minecraft.stats.StatisticsManagerServer {
    private final EntityPlayer player;

    public PlayerStats(EntityPlayer player) {
        super(null, null);
        this.player = player;
    }

    @Override public int readStat(StatBase stat) { return stat == null ? 0 : Engine.stat(player, stat.statId, Engine.STAT_READ, 0); }

    /** vanilla's StatisticsManager.increaseStat: unlockAchievement(player, stat, readStat(stat) + amount) */
    @Override public void increaseStat(EntityPlayer playerIn, StatBase stat, int amount) {
        if (stat != null) unlockAchievement(playerIn, stat, readStat(stat) + amount);
    }

    @Override public void unlockAchievement(EntityPlayer playerIn, StatBase stat, int value) {
        if (stat != null) Engine.stat(player, stat.statId, Engine.STAT_SET, value);
    }

    /* the file and the packets are the engine's */
    @Override public void readStatFile() {}
    @Override public void saveStatFile() {}
    @Override public void markAllDirty() {}
    @Override public void sendStats(net.minecraft.entity.player.EntityPlayerMP playerIn) {}
}
