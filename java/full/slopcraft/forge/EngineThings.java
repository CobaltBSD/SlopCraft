/* EngineThings - the Lua mods' blocks and items, as Forge's registries see them.
 *
 * The Lua API (src/mods.h) registers its blocks and items into the engine before the Forge layer starts, and Forge's
 * registries would not know them: a stack of a Lua mod's item then had no Java form, so it read as empty everywhere a
 * Forge mod handles stacks - in its machine's slots (which wrote the "empty" back and deleted the item), its recipes,
 * the ore dictionary - and a Lua mod's block read as air to a Forge mod's code. Here each of them gets a stand-in of
 * its own name in Forge's registries: a block at the very id the engine gave it (so a state id means the same block
 * on both sides) and an item (an ItemBlock for a block's item form). The engine keeps doing everything a Lua block
 * or item does - it is never asked of these; they only give the Java side something to hold and compare.
 *
 * The ore dictionary is one on both sides: the Lua mods' names go into Forge's OreDictionary as the layer starts
 * (and whenever one is added later, Registrar.engineOre), and Forge's - vanilla's own entries and every Forge mod's -
 * into the engine's when the mods have finished loading (Registrar.forgeOres), so "ore:ingotCopper" in a Lua recipe
 * takes a Forge mod's copper ingot, and a Forge mod's recipe for ingotCopper takes the Lua mod's. */
package slopcraft.forge;

import net.minecraft.block.Block;
import net.minecraft.block.SoundType;
import net.minecraft.block.material.Material;
import net.minecraft.block.properties.PropertyInteger;
import net.minecraft.block.state.BlockStateContainer;
import net.minecraft.block.state.IBlockState;
import net.minecraft.item.Item;
import net.minecraft.item.ItemBlock;

import java.util.Random;

final class EngineThings {
    private EngineThings() {}

    /** a stand-in for something the engine owns: the layer never hands it to the engine as a Forge mod's */
    interface Proxy {}

    static boolean isProxy(Object o) { return o instanceof Proxy; }

    /** IForgeRegistryEntry.Impl.setRegistryName, without its GameData.checkPrefix: that takes the active mod container
     *  (none while the layer starts) for the owner, and warned of every Lua mod's name as a "Potentially Dangerous
     *  alternative prefix" */
    static void name(net.minecraftforge.registries.IForgeRegistryEntry.Impl<?> o, net.minecraft.util.ResourceLocation rl) {
        try {
            java.lang.reflect.Field f = net.minecraftforge.registries.IForgeRegistryEntry.Impl.class.getDeclaredField("registryName");
            f.setAccessible(true);
            f.set(o, rl);
        } catch (ReflectiveOperationException | RuntimeException e) {
            o.setRegistryName(rl);
        }
    }

    /** a Lua mod's block: its material, hardness, light and drops as the Lua mod gave them, and one "meta" property
     *  when it has more than one state, so every state the engine stores has a Java state of the same number */
    static final class LuaBlock extends Block implements Proxy {
        private static int pendingStates;                  // createBlockState runs inside Block's constructor
        private static PropertyInteger pendingProp;
        private final PropertyInteger meta;
        private final int states, dropCount, shape;
        private final String drop;

        static LuaBlock make(String material, int states, String drop, int dropCount, int shape) {
            synchronized (LuaBlock.class) {
                pendingStates = Math.max(1, Math.min(16, states));
                pendingProp = pendingStates > 1 ? PropertyInteger.create("meta", 0, pendingStates - 1) : null;
                return new LuaBlock(material(material), pendingStates, pendingProp, drop, dropCount, shape);
            }
        }

        private LuaBlock(Material m, int states, PropertyInteger meta, String drop, int dropCount, int shape) {
            super(m);
            this.states = states;
            this.meta = meta;
            this.drop = drop == null ? "" : drop;
            this.dropCount = dropCount;
            this.shape = shape;
            setCreativeTab(null);
        }

        LuaBlock tune(float hardness, float resistance, int light, String sound) {
            if (hardness < 0.0F) setBlockUnbreakable(); else setHardness(hardness);
            setResistance(resistance);
            if (light > 0) setLightLevel(Math.min(15, light) / 15.0F);
            setSoundType(sound(sound));
            if ((shape & 1) == 0) setLightOpacity(0);
            return this;
        }

        @Override protected BlockStateContainer createBlockState() {
            return pendingProp != null ? new BlockStateContainer(this, pendingProp) : new BlockStateContainer(this);
        }

        @Override public IBlockState getStateFromMeta(int m) {
            return meta != null && m >= 0 && m < states ? getDefaultState().withProperty(meta, m) : getDefaultState();
        }

        @Override public int getMetaFromState(IBlockState s) { return meta != null ? s.getValue(meta) : 0; }

        @Override public boolean isOpaqueCube(IBlockState s) { return (shape & 1) != 0; }
        @Override public boolean isFullCube(IBlockState s) { return (shape & 2) != 0; }

        @Override public Item getItemDropped(IBlockState s, Random r, int fortune) {
            if (drop.isEmpty()) return Item.getItemFromBlock(this);
            Item it = Item.getByNameOrId(drop);
            return it != null ? it : net.minecraft.init.Items.AIR;
        }

        @Override public int quantityDropped(Random r) { return !drop.isEmpty() && dropCount > 0 ? dropCount : 1; }
        @Override public int damageDropped(IBlockState s) { return 0; }
    }

    static final class LuaItem extends Item implements Proxy {
        LuaItem(int maxStack) { setMaxStackSize(Math.max(1, Math.min(64, maxStack))); setCreativeTab(null); }
    }

    static final class LuaItemBlock extends ItemBlock implements Proxy {
        LuaItemBlock(Block b, int maxStack) { super(b); setMaxStackSize(Math.max(1, Math.min(64, maxStack))); setCreativeTab(null); }
    }

    /* luareg: the Lua mods' other registry entries (src/mods_reg.c), each at the number the engine holds it under, so a
     * Forge mod's potion, enchantment, biome, profession or sound takes another and a Forge mod's code that looks one
     * of them up by name finds something of its kind. The engine answers for all of them itself. */
    static final class LuaPotion extends net.minecraft.potion.Potion implements Proxy {
        LuaPotion(String key) { super(false, 0xFFFFFF); setPotionName(key); }
    }

    static final class LuaPotionType extends net.minecraft.potion.PotionType implements Proxy {
        LuaPotionType(String base) { super(base); }
    }

    static final class LuaEnchantment extends net.minecraft.enchantment.Enchantment implements Proxy {
        LuaEnchantment(String key) {
            super(net.minecraft.enchantment.Enchantment.Rarity.COMMON, net.minecraft.enchantment.EnumEnchantmentType.ALL,
                  new net.minecraft.inventory.EntityEquipmentSlot[] {net.minecraft.inventory.EntityEquipmentSlot.MAINHAND});
            setName(key);
        }
    }

    static final class LuaBiome extends net.minecraft.world.biome.Biome implements Proxy {
        LuaBiome(String name) { super(new net.minecraft.world.biome.Biome.BiomeProperties(name)); }
    }

    static final class LuaProfession extends net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerProfession implements Proxy {
        LuaProfession(String name) {
            super(name, "minecraft:textures/entity/villager/villager.png", "minecraft:textures/entity/zombie_villager/zombie_villager.png");
            // one career of its own name, so that Forge code asking a villager of it for a career (getCareer) has one
            new net.minecraftforge.fml.common.registry.VillagerRegistry.VillagerCareer(this, name.substring(name.indexOf(':') + 1));
        }
    }

    static final class LuaSound extends net.minecraft.util.SoundEvent implements Proxy {
        LuaSound(net.minecraft.util.ResourceLocation rl) { super(rl); }
    }

    static Material material(String name) {
        switch (name) {
            case "ground": return Material.GROUND;
            case "wood": return Material.WOOD;
            case "iron": return Material.IRON;
            case "glass": return Material.GLASS;
            case "cloth": return Material.CLOTH;
            case "sand": return Material.SAND;
            case "plants": return Material.PLANTS;
            case "clay": return Material.CLAY;
            case "ice": return Material.ICE;
            default: return Material.ROCK;
        }
    }

    static SoundType sound(String name) {
        switch (name) {
            case "wood": return SoundType.WOOD;
            case "ground": return SoundType.GROUND;
            case "plant": return SoundType.PLANT;
            case "metal": return SoundType.METAL;
            case "glass": return SoundType.GLASS;
            case "cloth": return SoundType.CLOTH;
            case "sand": return SoundType.SAND;
            case "snow": return SoundType.SNOW;
            case "ladder": return SoundType.LADDER;
            case "anvil": return SoundType.ANVIL;
            case "slime": return SoundType.SLIME;
            default: return SoundType.STONE;
        }
    }
}
