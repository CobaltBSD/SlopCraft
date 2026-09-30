/* net.minecraftforge.common.util.EnumHelper, for a Java 9+ JVM. Forge's makes a new enum constant through
 * sun.reflect.ReflectionFactory's constructor accessors and writes $VALUES by clearing Field.modifiers - both gone
 * after Java 8. Here the constant is made by the enum's own constructor through a MethodHandle (which, unlike
 * Constructor.newInstance, does not refuse an enum), and the static final $VALUES and Class's enum caches are
 * written with Unsafe (slopcraft.forge.Reflect.setField). Everything a caller sees is Forge's: the same methods, the
 * same parameter tables, the same null for an enum it does not know and the same exceptions. */
package net.minecraftforge.common.util;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Array;
import java.lang.reflect.Field;
import java.lang.reflect.Modifier;
import java.util.function.BiPredicate;

import com.google.common.base.Predicate;
import net.minecraft.block.BlockPressurePlate.Sensitivity;
import net.minecraft.block.material.Material;
import net.minecraft.enchantment.EnumEnchantmentType;
import net.minecraft.entity.EntityLiving;
import net.minecraft.entity.EnumCreatureAttribute;
import net.minecraft.entity.EnumCreatureType;
import net.minecraft.entity.item.EntityPainting.EnumArt;
import net.minecraft.entity.passive.HorseArmorType;
import net.minecraft.entity.passive.IAnimals;
import net.minecraft.entity.player.EntityPlayer.SleepResult;
import net.minecraft.item.EnumAction;
import net.minecraft.item.EnumRarity;
import net.minecraft.item.Item;
import net.minecraft.item.Item.ToolMaterial;
import net.minecraft.item.ItemArmor.ArmorMaterial;
import net.minecraft.util.SoundEvent;
import net.minecraft.util.math.BlockPos;
import net.minecraft.util.math.RayTraceResult;
import net.minecraft.util.text.TextFormatting;
import net.minecraft.world.EnumSkyBlock;
import net.minecraft.world.IBlockAccess;
import net.minecraft.world.gen.structure.StructureStrongholdPieces.Stronghold.Door;
import net.minecraftforge.fml.common.FMLLog;

public class EnumHelper {
    private static Class<?>[][] commonTypes = {
        {EnumAction.class},
        {ArmorMaterial.class, String.class, int.class, int[].class, int.class, SoundEvent.class, float.class},
        {EnumArt.class, String.class, int.class, int.class, int.class, int.class},
        {EnumCreatureAttribute.class},
        {EnumCreatureType.class, Class.class, int.class, Material.class, boolean.class, boolean.class},
        {Door.class},
        {EnumEnchantmentType.class, Predicate.class},
        {Sensitivity.class},
        {RayTraceResult.Type.class},
        {EnumSkyBlock.class, int.class},
        {SleepResult.class},
        {ToolMaterial.class, int.class, int.class, float.class, float.class, int.class},
        {EnumRarity.class, TextFormatting.class, String.class},
        {HorseArmorType.class, String.class, int.class},
        {EntityLiving.SpawnPlacementType.class, BiPredicate.class}
    };

    public static EnumAction addAction(String name) { return addEnum(EnumAction.class, name); }
    public static ArmorMaterial addArmorMaterial(String name, String textureName, int durability, int[] reductionAmounts, int enchantability, SoundEvent soundOnEquip, float toughness) {
        return addEnum(ArmorMaterial.class, name, textureName, durability, reductionAmounts, enchantability, soundOnEquip, toughness);
    }
    public static EnumArt addArt(String name, String tile, int sizeX, int sizeY, int offsetX, int offsetY) {
        return addEnum(EnumArt.class, name, tile, sizeX, sizeY, offsetX, offsetY);
    }
    public static EnumCreatureAttribute addCreatureAttribute(String name) { return addEnum(EnumCreatureAttribute.class, name); }
    public static EnumCreatureType addCreatureType(String name, Class<? extends IAnimals> typeClass, int maxNumber, Material material, boolean peaceful, boolean animal) {
        return addEnum(EnumCreatureType.class, name, typeClass, maxNumber, material, peaceful, animal);
    }
    public static Door addDoor(String name) { return addEnum(Door.class, name); }
    public static EnumEnchantmentType addEnchantmentType(String name, Predicate<Item> delegate) { return addEnum(EnumEnchantmentType.class, name, delegate); }
    public static Sensitivity addSensitivity(String name) { return addEnum(Sensitivity.class, name); }
    public static RayTraceResult.Type addMovingObjectType(String name) { return addEnum(RayTraceResult.Type.class, name); }
    public static EnumSkyBlock addSkyBlock(String name, int lightValue) { return addEnum(EnumSkyBlock.class, name, lightValue); }
    public static SleepResult addStatus(String name) { return addEnum(SleepResult.class, name); }
    public static ToolMaterial addToolMaterial(String name, int harvestLevel, int maxUses, float efficiency, float damage, int enchantability) {
        return addEnum(ToolMaterial.class, name, harvestLevel, maxUses, efficiency, damage, enchantability);
    }
    @Deprecated
    public static EnumRarity addRarity(String name, TextFormatting color, String displayName) { return addEnum(EnumRarity.class, name, color, displayName); }
    public static EntityLiving.SpawnPlacementType addSpawnPlacementType(String name, BiPredicate<IBlockAccess, BlockPos> predicate) {
        return addEnum(EntityLiving.SpawnPlacementType.class, name, predicate);
    }
    public static HorseArmorType addHorseArmor(String name, String textureLocation, int armorStrength) {
        return addEnum(HorseArmorType.class, name, textureLocation, armorStrength);
    }

    private static <T extends Enum<?>> T addEnum(Class<T> enumType, String enumName, Object... paramValues) {
        return addEnum(commonTypes, enumType, enumName, paramValues);
    }

    protected static <T extends Enum<?>> T addEnum(Class<?>[][] map, Class<T> enumType, String enumName, Object... paramValues) {
        for (Class<?>[] lookup : map) {
            if (lookup[0] == enumType) {
                Class<?>[] paramTypes = new Class<?>[lookup.length - 1];
                if (paramTypes.length > 0) System.arraycopy(lookup, 1, paramTypes, 0, paramTypes.length);
                return addEnum(enumType, enumName, paramTypes, paramValues);
            }
        }
        return null;
    }

    public static void testEnum(Class<? extends Enum<?>> enumType, Class<?>[] paramTypes) {
        addEnum(true, enumType, null, paramTypes, (Object[]) null);
    }

    public static <T extends Enum<?>> T addEnum(Class<T> enumType, String enumName, Class<?>[] paramTypes, Object... paramValues) {
        return addEnum(false, enumType, enumName, paramTypes, paramValues);
    }

    public static void setFailsafeFieldValue(Field field, Object target, Object value) throws Exception {
        slopcraft.forge.Reflect.setField(field, target, value);
    }

    private static Field valuesField(Class<?> enumType) {
        Field[] fields = enumType.getDeclaredFields();
        for (Field f : fields) if (f.getName().equals("$VALUES") || f.getName().equals("ENUM$VALUES")) return f;
        int flags = Modifier.STATIC | Modifier.FINAL | 0x1000;
        String valueType = "[L" + enumType.getName() + ";";
        for (Field f : fields) if ((f.getModifiers() & flags) == flags && f.getType().getName().equals(valueType)) return f;
        return null;
    }

    private static MethodHandle constructor(Class<?> enumType, Class<?>[] paramTypes) throws Exception {
        Class<?>[] all = new Class<?>[paramTypes.length + 2];
        all[0] = String.class;
        all[1] = int.class;
        System.arraycopy(paramTypes, 0, all, 2, paramTypes.length);
        MethodHandles.Lookup lookup = (MethodHandles.Lookup) MethodHandles.class
            .getMethod("privateLookupIn", Class.class, MethodHandles.Lookup.class).invoke(null, enumType, MethodHandles.lookup());
        return lookup.findConstructor(enumType, MethodType.methodType(void.class, all));
    }

    @SuppressWarnings("unchecked")
    private static <T extends Enum<?>> T addEnum(boolean test, Class<T> enumType, String enumName, Class<?>[] paramTypes, Object[] paramValues) {
        Field valuesField = valuesField(enumType);
        if (valuesField == null) {
            FMLLog.log.fatal("Could not find $VALUES field for enum: {}", enumType.getName());
            if (test) throw new RuntimeException("Could not find $VALUES field for enum: " + enumType.getName());
            return null;
        }
        if (test) {
            try { constructor(enumType, paramTypes); }
            catch (Exception e) { throw new RuntimeException("Could not find constructor for Enum " + enumType.getName(), e); }
            return null;
        }
        try {
            valuesField.setAccessible(true);
            T[] previous = (T[]) valuesField.get(null);
            Object[] args = new Object[(paramValues == null ? 0 : paramValues.length) + 2];
            args[0] = enumName;
            args[1] = previous.length;
            if (paramValues != null) System.arraycopy(paramValues, 0, args, 2, paramValues.length);
            T value = (T) constructor(enumType, paramTypes).invokeWithArguments(args);
            T[] now = (T[]) Array.newInstance(enumType, previous.length + 1);
            System.arraycopy(previous, 0, now, 0, previous.length);
            now[previous.length] = value;
            slopcraft.forge.Reflect.setField(valuesField, null, now);
            for (Field f : Class.class.getDeclaredFields()) {
                String n = f.getName();
                if (n.contains("enumConstantDirectory") || n.contains("enumConstants") || n.contains("enumVars"))
                    slopcraft.forge.Reflect.setField(f, enumType, null);
            }
            return value;
        } catch (Throwable e) {
            FMLLog.log.error("Error adding enum with EnumHelper.", e);
            throw new RuntimeException(e);
        }
    }
}
