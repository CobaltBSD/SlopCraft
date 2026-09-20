/* Minecraft 1.12.2 API subset, written from scratch for SlopCraft. */
package net.minecraft.nbt;

import java.util.UUID;
import net.minecraft.block.Block;
import net.minecraft.block.state.IBlockState;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.math.BlockPos;

public final class NBTUtil {
    public static NBTTagCompound createUUIDTag(UUID u) { NBTTagCompound c = new NBTTagCompound(); c.setLong("M", u.getMostSignificantBits()); c.setLong("L", u.getLeastSignificantBits()); return c; }
    public static UUID getUUIDFromTag(NBTTagCompound c) { return new UUID(c.getLong("M"), c.getLong("L")); }
    public static BlockPos getPosFromTag(NBTTagCompound c) { return new BlockPos(c.getInteger("X"), c.getInteger("Y"), c.getInteger("Z")); }
    public static NBTTagCompound createPosTag(BlockPos p) { NBTTagCompound c = new NBTTagCompound(); c.setInteger("X", p.getX()); c.setInteger("Y", p.getY()); c.setInteger("Z", p.getZ()); return c; }
    public static boolean areNBTEquals(NBTBase a, NBTBase b, boolean compareListsLoosely) {
        if (a == b || a == null) return true;
        if (b == null || !a.getClass().equals(b.getClass())) return false;
        if (a instanceof NBTTagCompound) {
            NBTTagCompound x = (NBTTagCompound) a, y = (NBTTagCompound) b;
            for (String k : x.getKeySet()) if (!areNBTEquals(x.getTag(k), y.getTag(k), compareListsLoosely)) return false;
            return true;
        }
        if (a instanceof NBTTagList && compareListsLoosely) {
            NBTTagList x = (NBTTagList) a, y = (NBTTagList) b;
            if (x.isEmpty()) return y.isEmpty();
            for (int i = 0; i < x.tagCount(); i++) {
                boolean found = false;
                for (int j = 0; j < y.tagCount() && !found; j++) found = areNBTEquals(x.get(i), y.get(j), true);
                if (!found) return false;
            }
            return true;
        }
        return a.equals(b);
    }
    public static IBlockState readBlockState(NBTTagCompound c) {
        if (!c.hasKey("Name", 8)) return net.minecraft.init.Blocks.AIR.getDefaultState();
        Block b = Block.REGISTRY.getObject(new ResourceLocation(c.getString("Name")));
        IBlockState s = b.getDefaultState();
        if (c.hasKey("Properties", 10)) {
            NBTTagCompound p = c.getCompoundTag("Properties");
            for (String k : p.getKeySet()) s = slopcraft.forge.SCBlockState.withValueName(s, k, p.getString(k));
        }
        return s;
    }
    public static NBTTagCompound writeBlockState(NBTTagCompound c, IBlockState s) {
        c.setString("Name", Block.REGISTRY.getNameForObject(s.getBlock()).toString());
        if (!s.getProperties().isEmpty()) {
            NBTTagCompound p = new NBTTagCompound();
            for (net.minecraft.block.properties.IProperty<?> prop : s.getPropertyKeys()) p.setString(prop.getName(), slopcraft.forge.SCBlockState.valueName(s, prop));
            c.setTag("Properties", p);
        }
        return c;
    }
}
