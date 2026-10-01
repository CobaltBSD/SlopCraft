/* Neutral - what an unwired member (a generated stub, java/tools/ShimGen.java) returns instead of null, where its type
 * has a value that means "nothing": an empty, mutable collection (a mod may add to the list it was handed), an empty
 * array, ItemStack.EMPTY, air, the origin, an empty string or tag, PASS. A mod that iterates the entities an unwired
 * query found, or reads the block state an unwired getter returned, then carries on as with nothing there, where a
 * null would have thrown out of its handler. ShimGen's Neutral.HAS lists the types this answers for; anything else
 * is null, as before. */
package slopcraft.forge;

import java.lang.reflect.Array;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;

public final class Neutral {
    private Neutral() {}

    public static Object of(Class<?> c) {
        if (c.isArray()) return Array.newInstance(c.getComponentType(), 0);
        switch (c.getName()) {
            case "java.util.List": case "java.util.ArrayList": case "java.util.Collection": case "java.lang.Iterable":
                return new ArrayList<>();
            case "java.util.Set": case "java.util.HashSet": return new HashSet<>();
            case "java.util.Map": case "java.util.HashMap": return new HashMap<>();
            case "java.util.Iterator": return Collections.emptyIterator();
            case "java.util.Optional": return java.util.Optional.empty();
            case "java.util.stream.Stream": return java.util.stream.Stream.empty();
            case "java.lang.String": return "";
            case "java.lang.Integer": return 0;
            case "java.lang.Long": return 0L;
            case "java.lang.Float": return 0.0F;
            case "java.lang.Double": return 0.0D;
            case "java.lang.Boolean": return Boolean.FALSE;
            case "com.google.common.base.Optional": return com.google.common.base.Optional.absent();
            case "com.google.common.collect.ImmutableList": return com.google.common.collect.ImmutableList.of();
            case "com.google.common.collect.ImmutableSet": return com.google.common.collect.ImmutableSet.of();
            case "com.google.common.collect.ImmutableMap": return com.google.common.collect.ImmutableMap.of();
            case "net.minecraft.item.ItemStack": return net.minecraft.item.ItemStack.EMPTY;
            case "net.minecraft.util.NonNullList": return net.minecraft.util.NonNullList.create();
            case "net.minecraft.util.math.BlockPos": return net.minecraft.util.math.BlockPos.ORIGIN;
            case "net.minecraft.util.math.Vec3d": return net.minecraft.util.math.Vec3d.ZERO;
            case "net.minecraft.nbt.NBTTagCompound": return new net.minecraft.nbt.NBTTagCompound();
            case "net.minecraft.nbt.NBTTagList": return new net.minecraft.nbt.NBTTagList();
            case "net.minecraft.util.text.ITextComponent": return new net.minecraft.util.text.TextComponentString("");
            case "net.minecraft.util.EnumActionResult": return net.minecraft.util.EnumActionResult.PASS;
            case "net.minecraft.block.state.IBlockState":
                // Blocks must not be touched before vanilla's Bootstrap has run: its initializer would fail for good
                return net.minecraft.init.Bootstrap.isRegistered() ? net.minecraft.init.Blocks.AIR.getDefaultState() : null;
            default: return null;
        }
    }
}
