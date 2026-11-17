/* Registrar, for the build against the real libraries: where Forge's registries meet the engine's.
 *
 * VANILLA runs for real: importVanilla is vanilla's own Bootstrap.register, which builds every block, item, sound,
 * potion, enchantment and biome into Forge's registries exactly as Forge's client does, so Blocks.STONE is the real
 * stone and the ids are vanilla's - which are the engine's too.
 *
 * MODS register the way they always do - RegistryEvent.Register<T> fired by Forge's own GameData, and
 * EntityRegistry / DimensionManager in preInit. push then walks the registries and hands the engine every entry
 * that is not vanilla's: its blocks at the ids Forge gave them (so a block state is the same number on both sides),
 * its items (with a two-way map, since the engine numbers mod items its own way), its entity types (on top of the
 * vanilla type their class extends), its dimensions (with what their WorldProvider says), its creative tabs, and
 * its jar as the source of its textures, models and translations. NativeBridge.flush registers all of it.
 *
 * HANDLES are how the engine names a Java object when it calls back (Bridge): an index into HANDLES, from 1. */
package slopcraft.forge;

import net.minecraft.block.Block;
import net.minecraft.block.SoundType;
import net.minecraft.block.material.Material;
import net.minecraft.creativetab.CreativeTabs;
import net.minecraft.entity.Entity;
import net.minecraft.entity.EntityList;
import net.minecraft.init.Bootstrap;
import net.minecraft.item.Item;
import net.minecraft.item.ItemBlock;
import net.minecraft.item.ItemStack;
import net.minecraft.util.ResourceLocation;
import net.minecraft.util.math.Vec3d;
import net.minecraft.world.DimensionType;
import net.minecraft.world.World;
import net.minecraft.world.WorldProvider;
import net.minecraftforge.fml.common.ModContainer;
import net.minecraftforge.fml.common.registry.EntityEntry;
import net.minecraftforge.fml.common.registry.ForgeRegistries;
import net.minecraftforge.registries.GameData;
import net.minecraftforge.registries.IForgeRegistryEntry;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

public final class Registrar {
    private Registrar() {}

    // ------------------------------------------------------------------ handles

    private static final List<Object> HANDLES = new ArrayList<>();
    private static final Map<Object, Integer> HANDLE_OF = new IdentityHashMap<>();
    private static final Map<Integer, String> OWNER = new HashMap<>();

    static { HANDLES.add(null); }            // 0 means "not a Forge object" on the engine side

    static int handle(Object o, String owner) {
        Integer h = HANDLE_OF.get(o);
        if (h != null) return h;
        HANDLES.add(o);
        int n = HANDLES.size() - 1;
        HANDLE_OF.put(o, n);
        OWNER.put(n, owner);
        return n;
    }

    /** the handle a Forge entity class was registered with (0: not one) */
    public static int entityHandleOf(Class<?> c) {
        Integer h = HANDLE_OF.get(c);
        return h != null && entityClassByHandle(h) != null ? h : 0;
    }

    static Item itemByHandle(int h) { Object o = h > 0 && h < HANDLES.size() ? HANDLES.get(h) : null; return o instanceof Item ? (Item) o : null; }
    static Block blockByHandle(int h) { Object o = h > 0 && h < HANDLES.size() ? HANDLES.get(h) : null; return o instanceof Block ? (Block) o : null; }
    @SuppressWarnings("unchecked")
    static Class<? extends Entity> entityClassByHandle(int h) {
        Object o = h > 0 && h < HANDLES.size() ? HANDLES.get(h) : null;
        return o instanceof Class ? (Class<? extends Entity>) o : null;
    }
    static String ownerOf(IForgeRegistryEntry<?> e) {
        ResourceLocation rl = e == null ? null : e.getRegistryName();
        return rl == null ? "?" : rl.getNamespace();
    }
    static String ownerOfEntity(int h) { return OWNER.getOrDefault(h, "?"); }

    // ------------------------------------------------------------------ items: the engine's ids and Forge's

    private static final Map<Integer, Item> ITEM_BY_ENGINE_ID = new HashMap<>();
    private static final Map<Item, Integer> ENGINE_ID_OF_ITEM = new IdentityHashMap<>();

    public static Item javaItem(int engineId) {
        Item it = ITEM_BY_ENGINE_ID.get(engineId);
        return it != null ? it : Item.getItemById(engineId);            // a vanilla item: the same id
    }

    public static int engineItemId(Item it) {
        Integer id = ENGINE_ID_OF_ITEM.get(it);
        return id != null ? id : Item.getIdFromItem(it);
    }

    // ------------------------------------------------------------------ lifecycle (ModLoader calls these)

    /** Vanilla's own registration: every vanilla registry, filled by vanilla's code. */
    public static void importVanilla() {
        try {
            Bootstrap.register();
            engineThings();                // before any mod's preInit, where a mod may register its blocks
            Host.log(0, "forge: vanilla registries: " + ForgeRegistries.BLOCKS.getValuesCollection().size() + " blocks, "
                        + ForgeRegistries.ITEMS.getValuesCollection().size() + " items, "
                        + ForgeRegistries.SOUND_EVENTS.getValuesCollection().size() + " sounds, "
                        + ForgeRegistries.BIOMES.getValuesCollection().size() + " biomes");
        } catch (Throwable t) {
            Host.log(2, "forge: vanilla's Bootstrap failed; Forge mods cannot register anything");
            Host.logThrowable(t);
        }
    }

    /** A Forge block's engine id is its Forge id (so Block.getStateId and the engine's state ids agree), and Forge
     *  hands out the lowest free id from 256 - which a Lua mod's block, registered before the layer starts, already
     *  has. Each Lua block therefore goes into Forge's registry first, at its engine id, as a stand-in of its own name
     *  (EngineThings), and each Lua item beside it; the Forge blocks take the ids after. An engine id no stand-in
     *  could take is blocked, as FML blocks the ids a world's saved map reserves. Then the Lua mods' ore names go
     *  into Forge's OreDictionary, their dimension ids are kept from Forge mods, and their mod ids from Forge's. */
    @SuppressWarnings("unchecked")
    private static void engineThings() {
        String[] lines;
        try { lines = Engine.luaRegistry(); } catch (Throwable t) { lines = null; }
        net.minecraftforge.registries.ForgeRegistry<Block> reg = (net.minecraftforge.registries.ForgeRegistry<Block>) ForgeRegistries.BLOCKS;
        java.lang.reflect.Method add = null, block = null;
        try {
            block = net.minecraftforge.registries.ForgeRegistry.class.getDeclaredMethod("block", int.class);
            block.setAccessible(true);
            add = net.minecraftforge.registries.ForgeRegistry.class.getDeclaredMethod("add", int.class, IForgeRegistryEntry.class, String.class);
            add.setAccessible(true);
        } catch (Throwable t) {
            Host.log(1, "forge: Forge's registry cannot take the Lua mods' blocks at their ids: " + t);
        }
        Map<String, Block> blocks = new HashMap<>();
        List<String[]> ores = new ArrayList<>();
        int nb = 0, ni = 0;
        for (String line : lines == null ? new String[0] : lines) {
            String[] f = line.split("\t", -1);
            try {
                switch (f[0]) {
                    case "M": ENGINE_MODS.add(f[1].toLowerCase(java.util.Locale.ROOT)); break;
                    case "B": {
                        int id = Integer.parseInt(f[1]);
                        ResourceLocation rl = new ResourceLocation(f[2]);
                        Object had = reg.getValue(id);                                      // air when empty
                        if (add == null || (had != null && had != net.minecraft.init.Blocks.AIR)) break;
                        EngineThings.LuaBlock b = EngineThings.LuaBlock.make(f[3], Integer.parseInt(f[8]), f[9], Integer.parseInt(f[10]),
                                                                             Integer.parseInt(f[11]))
                            .tune(Float.parseFloat(f[5]), Float.parseFloat(f[6]), Integer.parseInt(f[7]), f[4]);
                        EngineThings.name(b, rl);
                        b.setTranslationKey(rl.getNamespace() + "." + rl.getPath());
                        int got = (Integer) add.invoke(reg, id, b, rl.getNamespace());
                        if (got != id) Host.log(1, "forge: the Lua block " + rl + " (id " + id + ") took id " + got + " in Forge's registry");
                        blocks.put(f[2], b);
                        nb++;
                        break;
                    }
                    case "I": {
                        ResourceLocation rl = new ResourceLocation(f[2]);
                        if (ForgeRegistries.ITEMS.containsKey(rl)) break;
                        int max = Integer.parseInt(f[3]);
                        Block b = f[4].isEmpty() ? null : blocks.get(f[4]);
                        Item it = b != null ? new EngineThings.LuaItemBlock(b, max) : new EngineThings.LuaItem(max);
                        EngineThings.name(it, rl);
                        if (b == null) it.setTranslationKey(rl.getNamespace() + "." + rl.getPath());
                        ForgeRegistries.ITEMS.register(it);
                        int id = Integer.parseInt(f[1]);
                        ITEM_BY_ENGINE_ID.put(id, it);
                        ENGINE_ID_OF_ITEM.put(it, id);
                        ni++;
                        break;
                    }
                    case "O": ores.add(f); break;
                    case "D": net.minecraftforge.common.DimensionManager.sc_reserve(Integer.parseInt(f[1]), f[2]); break;
                    case "E": LUA_MOB_BASE.put(f[1], f[2]); break;
                    case "S": LUA_SMELTING.add(f); break;
                    case "R": LUA_RECIPES.add(f); break;
                    /* luareg: the Lua mods' potions, potion types, enchantments, biomes, professions and sounds, as
                     * stand-ins at the engine's numbers (EngineThings) */
                    case "P": case "T": case "N": case "G": case "V": case "U": luaEntry(f, add); break;
                    case "F": luaFluid(f); break;
                    default: break;
                }
            } catch (Throwable t) {
                Host.log(1, "forge: the Lua mods' " + line.replace('\t', ' ') + " has no Java stand-in: " + t);
            }
        }
        // whatever else the engine has at an id Forge would hand out (a stand-in that failed) stays the engine's
        int blocked = 0;
        for (int id = 256; block != null && id < 4096; id++) {
            if (!Engine.blockTaken(id)) continue;
            Object had = reg.getValue(id);
            if (had != null && had != net.minecraft.init.Blocks.AIR) continue;
            try { block.invoke(reg, id); blocked++; } catch (Throwable t) { Host.log(1, "forge: cannot reserve block id " + id + ": " + t); }
        }
        oresReady = true;
        for (String[] o : ores) engineOre(o[1], o[2]);
        if (nb + ni + blocked > 0)
            Host.log(0, "forge: the Lua mods' " + nb + " block(s) and " + ni + " item(s) are in Forge's registries at their engine ids"
                        + (blocked > 0 ? " (" + blocked + " more id(s) reserved)" : "") + "; " + ores.size() + " ore name(s) shared");
    }

    /** luareg: one of the Lua mods' other registry entries (src/mods_reg.c), "P\tid\tname" and the like, into Forge's
     *  registry of its kind at the engine's number */
    @SuppressWarnings({"rawtypes", "unchecked"})
    private static void luaEntry(String[] f, java.lang.reflect.Method add) throws Exception {
        int id = Integer.parseInt(f[1]);
        ResourceLocation rl = new ResourceLocation(f[2]);
        net.minecraftforge.registries.IForgeRegistry reg;
        IForgeRegistryEntry.Impl entry;
        switch (f[0]) {
            case "P": reg = ForgeRegistries.POTIONS; entry = new EngineThings.LuaPotion("effect." + rl.getNamespace() + "." + rl.getPath()); break;
            case "T": reg = ForgeRegistries.POTION_TYPES; entry = new EngineThings.LuaPotionType(rl.getPath()); break;
            case "N": reg = ForgeRegistries.ENCHANTMENTS; entry = new EngineThings.LuaEnchantment(rl.getNamespace() + "." + rl.getPath()); break;
            case "G": reg = ForgeRegistries.BIOMES; entry = new EngineThings.LuaBiome(rl.getPath()); break;
            case "V": reg = ForgeRegistries.VILLAGER_PROFESSIONS; entry = new EngineThings.LuaProfession(rl.toString()); break;
            case "U": reg = ForgeRegistries.SOUND_EVENTS; entry = new EngineThings.LuaSound(rl); break;
            default: return;
        }
        if (reg.containsKey(rl) || add == null) return;
        if (entry.getRegistryName() == null) EngineThings.name(entry, rl);
        int got = (Integer) add.invoke(reg, id, entry, rl.getNamespace());
        if (got != id) Host.log(1, "forge: the Lua mods' " + rl + " (id " + id + ") took id " + got + " in Forge's registry");
    }

    // ------------------------------------------------------------------ the ore dictionary, one for both front ends

    private static final Set<String> ENGINE_MODS = new HashSet<>();
    private static final Map<String, String> LUA_MOB_BASE = new HashMap<>();
    private static final List<String[]> LUA_SMELTING = new ArrayList<>();
    private static final List<String[]> LUA_RECIPES = new ArrayList<>();

    /** the vanilla type a Lua mod's mob starts from ("villager_golem"), whose class its Java view is; null for
     *  anything else */
    static String luaMobBase(String name) { return LUA_MOB_BASE.get(name); }
    private static boolean oresReady, pushingOres;

    /** a Lua mod's block or item's stand-in (EngineThings), which the engine draws, ticks and names itself */
    public static boolean isEngineThing(Object o) { return EngineThings.isProxy(o); }

    /** a Forge mod with a Lua mod's id: every name it registers would be the Lua mod's too (ModLoader leaves it out) */
    public static boolean engineModId(String id) { return id != null && ENGINE_MODS.contains(id.toLowerCase(java.util.Locale.ROOT)); }

    /** an entry of the engine's ore dictionary ("mod:name" or "mod:name@meta") into Forge's OreDictionary; the C side
     *  calls this for every entry made after the layer started (forge_ext.c ore_added) */
    public static void engineOre(String ore, String item) {
        if (!oresReady || pushingOres || ore == null || item == null) return;
        int at = item.indexOf('@');
        String name = at < 0 ? item : item.substring(0, at);
        try {
            int meta = at < 0 ? net.minecraftforge.oredict.OreDictionary.WILDCARD_VALUE : Integer.parseInt(item.substring(at + 1));
            Item it = Item.getByNameOrId(name.indexOf(':') < 0 ? "minecraft:" + name : name);
            if (it == null || it == net.minecraft.init.Items.AIR) return;
            net.minecraftforge.oredict.OreDictionary.registerOre(ore, new ItemStack(it, 1, meta));
        } catch (Throwable t) {
            Host.log(1, "forge: ore name " + ore + " for " + item + ": " + t);
        }
    }

    /** every entry of Forge's OreDictionary - vanilla's own, and the Forge mods' - into the engine's, once the mods
     *  have registered theirs (a Lua mod's own entries are there already) */
    static void forgeOres() {
        int n = 0;
        pushingOres = true;
        try {
            for (String name : net.minecraftforge.oredict.OreDictionary.getOreNames()) {
                for (ItemStack s : net.minecraftforge.oredict.OreDictionary.getOres(name, false)) {
                    if (s == null || s.isEmpty() || EngineThings.isProxy(s.getItem())) continue;
                    ResourceLocation rl = s.getItem().getRegistryName();
                    if (rl == null) continue;
                    int meta = s.getMetadata();
                    Engine.oreAdd(name, rl + (meta == net.minecraftforge.oredict.OreDictionary.WILDCARD_VALUE ? "" : "@" + meta));
                    n++;
                }
            }
        } catch (Throwable t) {
            Host.log(1, "forge: Forge's ore dictionary could not be shared with the engine: " + t);
        } finally {
            pushingOres = false;
        }
        if (n > 0) Host.log(0, "forge: " + n + " ore dictionary entries shared with the engine's");
        luaSmelting();
    }

    /** "mod:name" or "mod:name@meta" as a stack (no meta: any, for an input; 0 for an output), or null */
    static ItemStack engineStack(String spec, int count, boolean input) {
        int at = spec.indexOf('@');
        String name = at < 0 ? spec : spec.substring(0, at);
        Item it = Item.getByNameOrId(name.indexOf(':') < 0 ? "minecraft:" + name : name);
        if (it == null || it == net.minecraft.init.Items.AIR) return null;
        int meta = at >= 0 ? Integer.parseInt(spec.substring(at + 1)) : input ? net.minecraftforge.oredict.OreDictionary.WILDCARD_VALUE : 0;
        return new ItemStack(it, count, meta);
    }

    /** The Lua mods' smelting recipes into FurnaceRecipes, after the Forge mods' own (whose input wins where both
     *  have one, as FurnaceRecipes keeps the first): a Forge mod's furnace - IndustrialCraft's electric and induction
     *  furnaces - asks FurnaceRecipes, and the engine's furnace asks both. An "ore:" input is every item under the
     *  name now. */
    private static void luaSmelting() {
        int n = 0;
        for (String[] f : LUA_SMELTING) {
            try {
                ItemStack out = engineStack(f[2], Integer.parseInt(f[3]), false);
                if (out == null) continue;
                float xp = Float.parseFloat(f[4]);
                List<ItemStack> ins = new ArrayList<>();
                if (f[1].startsWith("ore:")) ins.addAll(net.minecraftforge.oredict.OreDictionary.getOres(f[1].substring(4), false));
                else { ItemStack in = engineStack(f[1], 1, true); if (in != null) ins.add(in); }
                for (ItemStack in : ins) {
                    if (in.isEmpty() || !net.minecraft.item.crafting.FurnaceRecipes.instance().getSmeltingResult(in).isEmpty()) continue;
                    net.minecraft.item.crafting.FurnaceRecipes.instance().addSmeltingRecipe(in.copy(), out.copy(), xp);
                    n++;
                }
            } catch (Throwable t) {
                Host.log(1, "forge: the Lua smelting recipe " + f[1] + " -> " + f[2] + " has no FurnaceRecipes entry: " + t);
            }
        }
        if (n > 0) Host.log(0, "forge: " + n + " smelting recipe(s) of the Lua mods in FurnaceRecipes");
    }

    /** [luasys] a Lua mod's fluid into Forge's FluidRegistry (one registry in Forge, so a Java mod's code sees it: its
     *  FluidRegistry.getFluid, FluidUtil.getFluidContained of a universal bucket holding it, a tank it fills), before
     *  any Forge mod's preInit, as the Lua mods registered theirs before the layer started - "F", then (forge_ext.c
     *  n_lua_registry, mods.h g_lua_fluids_hook) name, mod, still, flowing, overlay, density, temperature, viscosity,
     *  luminosity, gaseous, colour, block, bucket, unlocalized name; {"F", "U"}: a Lua mod enabled the universal
     *  bucket, which forge:bucketfilled then is here too (universalBucket adopts the Lua item) */
    private static void luaFluid(String[] f) {
        if (f.length >= 2 && f[1].equals("U")) { enableUniversalBucket(); return; }
        if (f.length < 15) return;
        String name = f[1];
        net.minecraftforge.fluids.Fluid fl = new net.minecraftforge.fluids.Fluid(name, new ResourceLocation(f[3]), new ResourceLocation(f[4]),
            f[5].isEmpty() ? null : new ResourceLocation(f[5]), (int) Long.parseLong(f[11]));
        fl.setDensity(Integer.parseInt(f[6])).setTemperature(Integer.parseInt(f[7])).setViscosity(Integer.parseInt(f[8]))
          .setLuminosity(Integer.parseInt(f[9])).setGaseous(f[10].equals("1")).setUnlocalizedName(f[14]);
        if (!f[12].isEmpty()) {
            Block b = Block.getBlockFromName(f[12]);
            if (b != null && b != net.minecraft.init.Blocks.AIR) fl.setBlock(b);
        }
        // FluidRegistry.uniqueName: the active mod container's id - the Lua mod's, as a FluidRegistry.getModId asks
        net.minecraftforge.fml.common.Loader loader = net.minecraftforge.fml.common.Loader.instance();
        ModContainer was = loader.activeModContainer();
        try {
            ModContainer lua = luaModContainer(f[2]);
            if (lua != null) loader.setActiveModContainer(lua);
            net.minecraftforge.fluids.FluidRegistry.registerFluid(fl);
        } finally {
            loader.setActiveModContainer(was);
        }
        if (f[13].equals("1")) {
            enableUniversalBucket();
            net.minecraftforge.fluids.FluidRegistry.addBucketForFluid(fl);
        }
    }

    /** a stand-in ModContainer of a Lua mod's id, for FluidRegistry's unique names (null when none can be made) */
    private static ModContainer luaModContainer(String modid) {
        try {
            net.minecraftforge.fml.common.ModMetadata md = new net.minecraftforge.fml.common.ModMetadata();
            md.modId = modid;
            md.name = modid;
            return new net.minecraftforge.fml.common.DummyModContainer(md);
        } catch (Throwable t) {
            return null;
        }
    }

    /** FluidRegistry.enableUniversalBucket, which Forge allows only before the mods' pre-initialisation - when this
     *  runs - and refuses after (the flag set directly then: the Lua mods enabled it before the layer started) */
    private static void enableUniversalBucket() {
        net.minecraftforge.fluids.FluidRegistry.enableUniversalBucket();
        if (net.minecraftforge.fluids.FluidRegistry.isUniversalBucketEnabled()) return;
        try {
            java.lang.reflect.Field fd = net.minecraftforge.fluids.FluidRegistry.class.getDeclaredField("universalBucketEnabled");
            fd.setAccessible(true);
            fd.setBoolean(null, true);
        } catch (Throwable t) {
            Host.log(1, "forge: the universal bucket the Lua mods enabled: " + t);
        }
    }

    /** ForgeModContainer.registrItems: Forge's universal bucket (forge:bucketfilled), when a mod enabled it
     *  (FluidRegistry.enableUniversalBucket, from its static initialiser), with its FillBucketEvent handler */
    private static void universalBucket() {
        net.minecraftforge.common.MinecraftForge.EVENT_BUS.addListener(net.minecraftforge.fml.common.eventhandler.EventPriority.NORMAL, false,
            net.minecraftforge.event.RegistryEvent.Register.class, e -> {
                if (e.getGenericType() != Item.class || !net.minecraftforge.fluids.FluidRegistry.isUniversalBucketEnabled()) return;
                try {
                    net.minecraftforge.fluids.UniversalBucket b = new net.minecraftforge.fluids.UniversalBucket();
                    b.setTranslationKey("forge.bucketFilled");
                    @SuppressWarnings("unchecked")
                    net.minecraftforge.registries.IForgeRegistry<Item> reg = (net.minecraftforge.registries.IForgeRegistry<Item>) e.getRegistry();
                    // a Lua mod enabled it first (mod_lua_fluid.lua): forge:bucketfilled is the engine's item already,
                    // here its stand-in (EngineThings). Forge has one universal bucket, so this instance becomes that
                    // item - the stand-in's engine id both ways, ForgeModContainer's field, its FillBucketEvent handler,
                    // and the registry's entry of the name: registered over the stand-in, under Forge's own id, it is
                    // an override, which ForgeRegistry.add gives the overridden entry's number (so Item.REGISTRY names
                    // and numbers it, and a stack of it is saved as forge:bucketfilled) - rather than a second item
                    Item lua = ForgeRegistries.ITEMS.getValue(new ResourceLocation("forge", "bucketfilled"));
                    if (lua != null && EngineThings.isProxy(lua)) {
                        int id = engineItemId(lua);
                        net.minecraftforge.fml.common.Loader loader = net.minecraftforge.fml.common.Loader.instance();
                        ModContainer was = loader.activeModContainer();
                        try {
                            // registered as ForgeModContainer.registerItems registers it, with "forge" the active mod:
                            // the override's owner (ForgeRegistry.add asks the active container's id)
                            ModContainer forge = luaModContainer("forge");
                            if (forge != null) loader.setActiveModContainer(forge);
                            b.setRegistryName("forge", "bucketFilled");
                            reg.register(b);
                        } catch (Throwable t) {
                            Host.log(1, "forge: the universal bucket over the Lua mods' forge:bucketfilled: " + t);
                        } finally {
                            loader.setActiveModContainer(was);
                        }
                        ITEM_BY_ENGINE_ID.put(id, b);
                        ENGINE_ID_OF_ITEM.put(b, id);
                        net.minecraftforge.common.ForgeModContainer.getInstance().universalBucket = b;
                        net.minecraftforge.common.MinecraftForge.EVENT_BUS.register(b);
                        Host.log(0, "forge: the universal bucket is the Lua mods' forge:bucketfilled (engine id " + id + ", registry id "
                                 + Item.getIdFromItem(b) + ")");
                        return;
                    }
                    reg.register(b.setRegistryName("forge", "bucketFilled"));
                    net.minecraftforge.common.ForgeModContainer.getInstance().universalBucket = b;
                    net.minecraftforge.common.MinecraftForge.EVENT_BUS.register(b);
                    Host.log(0, "forge: the universal bucket (forge:bucketfilled) is registered");
                } catch (Throwable t) {
                    Host.log(1, "forge: the universal bucket: " + t);
                }
            });
    }

    private static boolean glDone;

    /** Minecraft.init's OpenGlHelper.initializeTextures, before FML loads the mods as in Forge: its flags (vertex
     *  buffers, framebuffers, shaders) and texture units from the engine's GL context, on the game's thread once the
     *  context is there (else after the resources: fireRegistryEvents) */
    public static void initGl() {
        if (glDone || !slopcraft.forge.client.GLBridge.init()) return;
        glDone = true;
        net.minecraft.client.renderer.OpenGlHelper.initializeTextures();
    }

    /** Forge's Loader order: every registry but the recipes before init, the recipes after the resources. */
    public static void fireRegistryEvents(boolean afterResources) {
        try {
            if (!afterResources) {
                universalBucket();
                net.minecraftforge.common.MinecraftForge.EVENT_BUS.post(new net.minecraftforge.event.RegistryEvent.NewRegistry());
                fireGameDataEvents(rl -> !rl.equals(GameData.RECIPES));
                push();
            } else {
                Recipes.loadJson();
                // Minecraft.init's OpenGlHelper.initializeTextures, if the GL context was not there to ask before the
                // mods' pre-initialisation (initGl)
                if (!glDone) {
                    glDone = true;
                    try { net.minecraft.client.renderer.OpenGlHelper.initializeTextures(); }
                    catch (Throwable t) { Host.log(1, "forge: OpenGlHelper.initializeTextures: " + t); }
                }
                fireGameDataEvents(rl -> rl.equals(GameData.RECIPES));
                Recipes.registerLua(LUA_RECIPES);
                Recipes.report();
            }
        } catch (Throwable t) {
            Host.log(2, "forge: registry events failed");
            Host.logThrowable(t);
        }
    }

    /** GameData.fireRegistryEvents, with the layer's @ObjectHolder injection (ObjectHolders) where Forge's own runs:
     *  after the blocks, after the items and after the rest - so a mod's Register<Item> handler already finds its
     *  blocks in its holder fields (Twilight Forest's ItemBlocks for TFBlocks.*), as it does under Forge. */
    private static void fireGameDataEvents(java.util.function.Predicate<ResourceLocation> filter) throws ReflectiveOperationException {
        java.lang.reflect.Field regs = net.minecraftforge.registries.RegistryManager.class.getDeclaredField("registries");
        regs.setAccessible(true);
        java.lang.reflect.Method event = net.minecraftforge.registries.ForgeRegistry.class.getDeclaredMethod("getRegisterEvent", ResourceLocation.class);
        event.setAccessible(true);
        Map<?, ?> all = (Map<?, ?>) regs.get(net.minecraftforge.registries.RegistryManager.ACTIVE);
        List<ResourceLocation> keys = new ArrayList<>();
        for (Object k : all.keySet()) keys.add((ResourceLocation) k);
        keys.sort((a, b) -> a.toString().compareToIgnoreCase(b.toString()));
        net.minecraftforge.fml.common.eventhandler.EventBus bus = net.minecraftforge.common.MinecraftForge.EVENT_BUS;
        for (ResourceLocation first : new ResourceLocation[] {GameData.BLOCKS, GameData.ITEMS}) {
            if (!filter.test(first) || all.get(first) == null) continue;
            bus.post((net.minecraftforge.fml.common.eventhandler.Event) event.invoke(all.get(first), first));
            net.minecraftforge.registries.ObjectHolderRegistry.INSTANCE.applyObjectHolders();
            ObjectHolders.apply();
        }
        for (ResourceLocation rl : keys) {
            if (!filter.test(rl) || rl.equals(GameData.BLOCKS) || rl.equals(GameData.ITEMS)) continue;
            bus.post((net.minecraftforge.fml.common.eventhandler.Event) event.invoke(all.get(rl), rl));
        }
        net.minecraftforge.registries.ObjectHolderRegistry.INSTANCE.applyObjectHolders();
        ObjectHolders.apply();
    }

    public static void afterInit() {
        // what was registered after the registry events - a dimension registered in postInit (Twilight Forest's),
        // an entity added in init - is given to the engine now (push skips what it gave already)
        try { push(); } catch (Throwable t) { Host.log(1, "forge: registering what the mods added in init: " + t); Host.logThrowable(t); }
        Entities.open();
        ChunkLoading.start();
        FluidEvents.start();
        try { if (Engine.wired) Villagers.push(); } catch (Throwable t) { Host.log(1, "forge: villager professions: " + t); Host.logThrowable(t); }
        tileIds();
        creativeSubtypes();
        forgeOres();
        if (Boolean.getBoolean("slopcraft.forge.dumpRegistries")) dumpRegistries();
    }

    /** -Dslopcraft.forge.dumpRegistries=true: every mod's registry entries into <gamedir>/forge-registries.txt, one
     *  "kind name [extra]" per line (block, item, entity, biome, dimension), so a test can place, give, summon and
     *  visit everything the mods registered without knowing them */
    private static void dumpRegistries() {
        StringBuilder b = new StringBuilder();
        for (Block bl : ForgeRegistries.BLOCKS.getValuesCollection()) {
            ResourceLocation rl = bl.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || EngineThings.isProxy(bl)) continue;
            boolean te = false;
            try { te = bl.hasTileEntity(bl.getDefaultState()); } catch (Throwable t) { }
            String mat = "?";
            try { mat = materialName(bl); } catch (Throwable t) { }
            b.append("block ").append(rl).append(' ').append(te ? "tile" : "-").append(' ').append(mat).append('\n');
        }
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection()) {
            ResourceLocation rl = it.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || EngineThings.isProxy(it)) continue;
            b.append("item ").append(rl).append(' ').append(it instanceof ItemBlock ? "block" : it.getClass().getName()).append('\n');
        }
        for (EntityEntry e : ForgeRegistries.ENTITIES.getValuesCollection()) {
            ResourceLocation rl = e.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft")) continue;
            b.append("entity ").append(rl).append(' ').append(e.getEntityClass().getName()).append(' ')
             .append(net.minecraft.entity.EntityLivingBase.class.isAssignableFrom(e.getEntityClass()) ? "living" : "other").append('\n');
        }
        for (net.minecraft.world.biome.Biome bi : ForgeRegistries.BIOMES.getValuesCollection()) {
            ResourceLocation rl = bi.getRegistryName();
            if (rl != null && !rl.getNamespace().equals("minecraft")) b.append("biome ").append(rl).append('\n');
        }
        for (Map.Entry<Integer, DimensionType> d : DIMENSIONS.entrySet())
            b.append("dimension ").append(d.getKey()).append(' ').append(d.getValue().getName()).append('\n');
        try {
            java.nio.file.Files.write(new java.io.File(Host.gameDir(), "forge-registries.txt").toPath(),
                                      b.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
        } catch (Throwable t) { Host.log(1, "forge: could not write forge-registries.txt: " + t); }
    }

    /** Every mod item's creative entries as its getSubItems lists them - metadata variants, charged tools - asked
     *  once the mods have finished loading, since a subtype list is often built from what postInit set up. */
    static void creativeSubtypes() {
        int items = 0, stacks = 0;
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection()) {
            ResourceLocation rl = it.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || EngineThings.isProxy(it)) continue;
            int id = engineItemId(it);
            CreativeTabs tab;
            try { tab = it.getCreativeTab(); } catch (Throwable t) { continue; }
            if (id <= 0 || tab == null) continue;
            net.minecraft.util.NonNullList<ItemStack> sub = net.minecraft.util.NonNullList.create();
            try { it.getSubItems(tab, sub); }
            catch (Throwable t) { Host.log(1, "forge: " + rl + ".getSubItems failed: " + t); continue; }
            java.util.List<ItemStack> mine = new java.util.ArrayList<>();
            for (ItemStack s : sub) if (s != null && !s.isEmpty() && s.getItem() == it) mine.add(s);
            if (mine.isEmpty()) {
                // on its tab by name only: getSubItems lists nothing there (a block the mod keeps out of creative,
                // an item it shows only in the search tab), and vanilla's menu then shows nothing for it either
                NativeBridge.creativeSubtypes(id, new int[0], new byte[0][]);
                continue;
            }
            int[] damages = new int[mine.size()];
            byte[][] tags = new byte[mine.size()][];
            for (int i = 0; i < mine.size(); i++) {
                ItemStack s = mine.get(i);
                damages[i] = s.getMetadata();
                tags[i] = s.getTagCompound() == null ? null : Tiles.bytes(s.getTagCompound());
            }
            NativeBridge.creativeSubtypes(id, damages, tags);
            items++;
            stacks += mine.size();
        }
        Host.log(0, "forge: " + stacks + " creative entries from the subtypes of " + items + " item(s)");
    }

    /** every mod tile entity id in TileEntity's registry, for the engine's records (Tiles.id) */
    static void tileIds() {
        for (java.lang.reflect.Field f : net.minecraft.tileentity.TileEntity.class.getDeclaredFields()) {
            if (!java.lang.reflect.Modifier.isStatic(f.getModifiers()) || !net.minecraft.util.registry.RegistryNamespaced.class.isAssignableFrom(f.getType())) continue;
            try {
                f.setAccessible(true);
                net.minecraft.util.registry.RegistryNamespaced<?, ?> reg = (net.minecraft.util.registry.RegistryNamespaced<?, ?>) f.get(null);
                for (Object k : reg.getKeys()) {
                    String id = k.toString();
                    if (!id.startsWith("minecraft:")) Tiles.id(id);
                }
            } catch (ReflectiveOperationException e) {
                Host.log(1, "forge: cannot read the tile entity registry: " + e);
            }
        }
    }

    // ------------------------------------------------------------------ dimensions (DimensionManager calls this)

    private static final Map<Integer, DimensionType> DIMENSIONS = new LinkedHashMap<>();

    public static void dimension(int id, DimensionType type) {
        DIMENSIONS.put(id, type);
        try {
            Class<? extends WorldProvider> c = type.createDimension().getClass();
            Peers.MOD_PROVIDERS.put(id, c);
        } catch (Throwable t) {
            Host.log(1, "forge: dimension " + id + " (" + type.getName() + ") has no usable WorldProvider: " + t);
        }
    }

    // ------------------------------------------------------------------ the push

    private static final Set<String> PUSHED = new HashSet<>();

    static void push() {
        int blocks = 0, items = 0, entities = 0, dims = 0;
        for (ModContainer mc : ModLoader.containers())
            if (mc.getSource() != null) NativeBridge.addSource(mc.getModId(), mc.getName(), mc.getSource().getAbsolutePath());
        Map<CreativeTabs, String> tabs = new IdentityHashMap<>();
        // the creative tabs first: an item names its tab, and a tab the engine does not know yet is an error
        for (Block b : ForgeRegistries.BLOCKS.getValuesCollection())
            if (b.getRegistryName() != null && !b.getRegistryName().getNamespace().equals("minecraft") && !EngineThings.isProxy(b))
                tabName(b.getCreativeTab(), b.getRegistryName().getNamespace(), tabs);
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection())
            if (it.getRegistryName() != null && !it.getRegistryName().getNamespace().equals("minecraft") && !EngineThings.isProxy(it))
                tabName(it.getCreativeTab(), it.getRegistryName().getNamespace(), tabs);
        // in CreativeTabs' own order (the index each tab got when it was made), as vanilla's menu lists them: the
        // map is an identity map, whose order is the tabs' hash codes and so different on every run
        List<Map.Entry<CreativeTabs, String>> ordered = new ArrayList<>(tabs.entrySet());
        ordered.sort(java.util.Comparator.comparingInt(e -> e.getKey().getIndex()));
        for (Map.Entry<CreativeTabs, String> t : ordered) {
            ItemStack icon = ItemStack.EMPTY;
            try { icon = t.getKey().getIcon(); } catch (Throwable ignored) { /* an icon that needs the game running */ }
            if (icon == null) icon = ItemStack.EMPTY;   // getTabIconItem answered null: the mod sets its icon later (Underground Biomes, in init)
            String iconName = icon.isEmpty() || icon.getItem().getRegistryName() == null ? "" : icon.getItem().getRegistryName().toString();
            if (PUSHED.add("tab:" + t.getKey().getTabLabel()))
                NativeBridge.addCreativeTab(t.getValue(), tabId(t.getKey()), t.getKey().getTabLabel(), iconName);
        }

        for (Block b : ForgeRegistries.BLOCKS.getValuesCollection()) {
            ResourceLocation rl = b.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || EngineThings.isProxy(b) || !PUSHED.add("block:" + rl)) continue;
            int id = Block.getIdFromBlock(b);
            // Block's own accessors, which ignore their arguments here: its fields carry SRG names at run time,
            // so reading them by the MCP names this is written with would quietly find nothing
            float hardness, resistance;
            int light;
            try {
                hardness = b.getBlockHardness(b.getDefaultState(), null, null);
                resistance = b.getExplosionResistance(null) * 5.0F / 3.0F;    // back to setResistance's argument
                light = b.getLightValue(b.getDefaultState());
            } catch (Throwable t) { hardness = 1.5F; resistance = 10.0F; light = 0; }
            String tab = tabName(b.getCreativeTab(), rl.getNamespace(), tabs);
            int shape;   // 1: isOpaqueCube, 2: isFullCube (of the default state), 4: a BlockLeaves, 8: isWood,
                         // 16: Block.lightOpacity follows in bits 8..15
            try {
                shape = (b.getDefaultState().isOpaqueCube() ? 1 : 0) | (b.getDefaultState().isFullCube() ? 2 : 0)
                        | (b instanceof net.minecraft.block.BlockLeaves ? 4 : 0);
            } catch (Throwable t) { shape = 3; }
            // what the engine's world generator asks of a block beyond its material: Forge's isWood (a tree may grow
            // through it: WorldGenAbstractTree.isReplaceable) and the light opacity its constructor set (a
            // BlockLeaves' 1 puts a canopy in the height map, as vanilla's leaves are)
            try { if (b.isWood(null, net.minecraft.util.math.BlockPos.ORIGIN)) shape |= 8; } catch (Throwable t) { }
            try { shape |= 16 | (Math.max(0, Math.min(255, b.getLightOpacity(b.getDefaultState()))) << 8); } catch (Throwable t) { }
            if (NativeBridge.addBlock(rl.getNamespace(), rl.getPath(), id, hardness, resistance, light,
                                      materialName(b), soundName(b), shape, handle(b, rl.getNamespace()), tab,
                                      Blocks.props(b), Blocks.callbacks(b), Blocks.tickRate(b))) {
                blocks++;
                Blocks.pushExtra(b, id);
            }
            if (Boolean.getBoolean("slopcraft.forge.listBlocks")) Host.log(0, "forge: block " + rl + " (id " + id + ")");
        }
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection()) {
            ResourceLocation rl = it.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || EngineThings.isProxy(it) || !PUSHED.add("item:" + rl)) continue;
            String block = it instanceof ItemBlock && ((ItemBlock) it).getBlock().getRegistryName() != null
                           ? ((ItemBlock) it).getBlock().getRegistryName().toString() : "";
            String tab = tabName(it.getCreativeTab(), rl.getNamespace(), tabs);
            int stack;
            try { stack = it.getItemStackLimit(new ItemStack(it)); } catch (Throwable t) { stack = 64; }
            int maxDamage;
            boolean subtypes;
            try { maxDamage = it.getMaxDamage(); subtypes = it.getHasSubtypes(); } catch (Throwable t) { maxDamage = 0; subtypes = false; }
            if (NativeBridge.addItem(rl.getNamespace(), rl.getPath(), stack, block, handle(it, rl.getNamespace()), tab,
                                     maxDamage, subtypes)) items++;
        }
        for (EntityEntry e : ForgeRegistries.ENTITIES.getValuesCollection()) {
            ResourceLocation rl = e.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || !PUSHED.add("entity:" + rl)) continue;
            Class<? extends Entity> cls = e.getEntityClass();
            String base = vanillaBase(cls);
            if (base == null) base = fallbackBase(cls);
            // a living thing the mod simulates needs a living engine entity (health, damage, potions) under it, even
            // with no vanilla class of its own between (Twilight Forest's hydra is a bare EntityLiving)
            if (base == null && net.minecraft.entity.EntityLivingBase.class.isAssignableFrom(cls) && Sim.isSimClass(cls))
                base = net.minecraft.entity.monster.IMob.class.isAssignableFrom(cls) ? "husk" : "pig";
            if (base == null) base = "";   // an entity of the mod's own kind: its Java ticks, saves and draws it
            float w = 0.0F, h = 0.0F;
            String skin = null;
            boolean collidable = false, pushable = false, solid = false;
            Entity template = null;
            try {
                template = Peers.construct(cls, Peers.world(0, false));
                w = template.width;
                h = template.height;
                try {
                    collidable = template.canBeCollidedWith();
                    pushable = template.canBePushed();
                    solid = template.getCollisionBoundingBox() != null;
                } catch (Throwable ignored) { /* the defaults */ }
                skin = net.minecraftforge.fml.client.registry.RenderingRegistry.sc_texture(cls, template);
            } catch (Throwable t) {
                Throwable c = t;
                while (c.getCause() != null && c.getCause() != c) c = c.getCause();
                Host.log(1, "forge: could not construct " + cls.getName() + " to measure it: " + c);
                if (c != t) Host.logThrowable(c);
            }
            net.minecraft.entity.EntityList.EntityEggInfo egg = e.getEgg();
            // a mob whose Render is the mod's own RenderLiving (its own ModelBase) is drawn by it, not as its base
            if (!base.isEmpty() && net.minecraftforge.fml.client.registry.RenderingRegistry.sc_rendersItself(cls))
                JAVA_RENDER.add(rl);
            if (NativeBridge.addEntity(rl.getNamespace(), rl.getPath(), base, skin == null ? "" : skin,
                                       e.getName() == null ? "" : e.getName(), w, h, category(cls),
                                       egg == null ? 0 : egg.primaryColor, egg == null ? 0 : egg.secondaryColor,
                                       handle(cls, rl.getNamespace()))) {
                entities++;
                if (base.isEmpty()) NativeBridge.entityFlags(rl.getNamespace(), rl.getPath(), collidable, pushable, solid);
                Sim.register(rl.getNamespace(), rl.getPath(), cls, template);
                // the vanilla methods the mod's class has its own of, which the engine then calls (Bridge.entityDamaged)
                int ov = (overrides(cls, "func_70097_a", "attackEntityFrom", net.minecraft.util.DamageSource.class, float.class) ? 1 : 0)
                       | (overrides(cls, "func_184231_a", "updateFallState", double.class, boolean.class,
                                    net.minecraft.block.state.IBlockState.class, net.minecraft.util.math.BlockPos.class) ? 2 : 0)
                       | (overrides(cls, "func_184178_b", "addTrackingPlayer", net.minecraft.entity.player.EntityPlayerMP.class)
                          || overrides(cls, "func_184203_c", "removeTrackingPlayer", net.minecraft.entity.player.EntityPlayerMP.class) ? 4 : 0);
                if (ov != 0) NativeBridge.entityOverrides(rl.getNamespace(), rl.getPath(), ov);
                // EntityRegistry.registerModEntity's tracking numbers
                try {
                    net.minecraftforge.fml.common.registry.EntityRegistry.EntityRegistration reg =
                        net.minecraftforge.fml.common.registry.EntityRegistry.instance().lookupModSpawn(cls, true);
                    if (reg != null) NativeBridge.entityTracking(rl.getNamespace(), rl.getPath(), reg.getTrackingRange(),
                                                                 reg.getUpdateFrequency(), reg.sendsVelocityUpdates());
                } catch (Throwable t) { /* the defaults */ }
            }
        }
        for (ResourceLocation rl : JAVA_RENDER) {
            if (PUSHED.add("jrender:" + rl)) NativeBridge.entityJavaRender(rl.getNamespace(), rl.getPath());
        }
        for (net.minecraft.world.biome.Biome b : ForgeRegistries.BIOMES.getValuesCollection()) {
            ResourceLocation rl = b.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || EngineThings.isProxy(b) || !PUSHED.add("biome:" + rl)) continue;
            pushBiome(b);
        }
        for (Map.Entry<Integer, DimensionType> d : DIMENSIONS.entrySet()) {
            if (!PUSHED.add("dim:" + d.getKey())) continue;
            if (pushDimension(d.getKey(), d.getValue())) dims++;
        }
        NativeBridge.flush();
        // the blocks whose states carry a tile entity, and the tile entity ids the mods registered
        for (Block b : ForgeRegistries.BLOCKS.getValuesCollection()) {
            ResourceLocation rl = b.getRegistryName();
            if (rl != null && !rl.getNamespace().equals("minecraft") && !EngineThings.isProxy(b)) Tiles.block(b, Block.getIdFromBlock(b));
        }
        tileIds();
        for (Item it : ForgeRegistries.ITEMS.getValuesCollection()) {
            ResourceLocation rl = it.getRegistryName();
            if (rl == null || rl.getNamespace().equals("minecraft") || EngineThings.isProxy(it)) continue;
            int id = NativeBridge.itemId(rl.toString());
            if (id > 0) { ITEM_BY_ENGINE_ID.put(id, it); ENGINE_ID_OF_ITEM.put(it, id); }
        }
        Host.log(0, "forge: gave the engine " + blocks + " block(s), " + items + " item(s), " + entities + " entity type(s), "
                    + dims + " dimension(s)");
    }

    /** a mod's biome for the engine's client and weather: its climate, water colour, and its grass and foliage colour
     *  where the biome's class makes them a constant (asked at two places; a colour that changes with the place is
     *  the colour map's at the biome's climate) */
    /** the biome's class has its own version of the method (a vanilla Biome's is the colour map's at its climate) */
    private static boolean overrides(net.minecraft.world.biome.Biome b, String... names) {
        for (String n : names) {
            try { return b.getClass().getMethod(n, net.minecraft.util.math.BlockPos.class).getDeclaringClass() != net.minecraft.world.biome.Biome.class; }
            catch (NoSuchMethodException ignored) { /* the other name */ }
        }
        return false;
    }

    private static void pushBiome(net.minecraft.world.biome.Biome b) {
        try {
            slopcraft.forge.client.Models.loadColormaps();
            int id = net.minecraft.world.biome.Biome.getIdForBiome(b);
            if (id < 0 || id > 255) return;
            net.minecraft.util.math.BlockPos p1 = new net.minecraft.util.math.BlockPos(0, 64, 0), p2 = new net.minecraft.util.math.BlockPos(1000, 64, -777);
            int grass = -1, foliage = -1;
            if (overrides(b, "func_180627_b", "getGrassColorAtPos"))
                try { int a = b.getGrassColorAtPos(p1), c = b.getGrassColorAtPos(p2); if (a == c) grass = a & 0xFFFFFF; } catch (Throwable t) { /* the map's */ }
            if (overrides(b, "func_180625_c", "getFoliageColorAtPos"))
                try { int a = b.getFoliageColorAtPos(p1), c = b.getFoliageColorAtPos(p2); if (a == c) foliage = a & 0xFFFFFF; } catch (Throwable t) { /* the map's */ }
            NativeBridge.addBiome(id, b.getBiomeName(), String.valueOf(b.getRegistryName()), b.getDefaultTemperature(), b.getRainfall(), b.getWaterColor(), grass, foliage,
                                  b.getEnableSnow(), b.canRain());
        } catch (Throwable t) {
            Host.log(1, "forge: biome " + b.getRegistryName() + ": " + t);
        }
    }

    /* A mod's WorldProvider, asked once: its generator (which of the engine's), its sky and fog, its respawn rule.
     * It is given a World of its own dimension first, as vanilla gives it one, because createChunkGenerator reads it. */
    private static boolean pushDimension(int id, DimensionType type) {
        String mod = "forge";
        try {
            World w = Peers.world(id, false);
            WorldProvider p = w.provider;
            int gen = 0;                                          // MOD_GEN_OVERWORLD
            String preset = "";
            Object g = null;
            boolean later = false;
            try { g = p.createChunkGenerator(); }
            catch (Throwable t) {
                // a generator that cannot be made yet - it reads what its mod loads later, when a server starts (the
                // Lost Cities' world styles) - is the mod's own: Worldgen makes it when the first chunk is asked for
                Host.log(0, "forge: dimension " + id + "'s generator cannot be made yet (" + t + "); it is made when the dimension generates");
                later = true;
            }
            if (later) { gen = 4; preset = Worldgen.register(id); }
            else if (g instanceof net.minecraft.world.gen.ChunkGeneratorFlat) { gen = 1; preset = ((net.minecraft.world.gen.ChunkGeneratorFlat) g).sc_options; }
            else if (g instanceof net.minecraft.world.gen.ChunkGeneratorHell) gen = 2;
            else if (g instanceof net.minecraft.world.gen.ChunkGeneratorEnd) gen = 3;
            else if (g != null && !(g instanceof net.minecraft.world.gen.ChunkGeneratorOverworld)
                     && !(g instanceof net.minecraft.world.gen.ChunkGeneratorDebug)) {
                // the mod's own IChunkGenerator: the engine asks Worldgen for each chunk
                gen = 4;                                          // MOD_GEN_CUSTOM
                preset = Worldgen.register(id);
            }
            int fog = -1;
            try {
                Vec3d f = p.getFogColor(0.0F, 0.0F);
                if (f != null) fog = (clamp(f.x) << 16) | (clamp(f.y) << 8) | clamp(f.z);
            } catch (Throwable ignored) { /* a fog colour that needs a player */ }
            boolean surface;
            try { surface = p.isSurfaceWorld(); } catch (Throwable t) { surface = false; }
            boolean respawn;
            try { respawn = p.canRespawnHere(); } catch (Throwable t) { respawn = false; }
            Class<?> pc = p.getClass();
            String owner = pc.getName();
            for (ModContainer mc : ModLoader.containers())
                if (mc.getMod() != null && pc.getName().startsWith(mc.getMod().getClass().getPackage().getName())) { owner = mc.getModId(); break; }
            mod = owner.indexOf('.') >= 0 ? "forge" : owner;
            int got = NativeBridge.addDimension(id, mod, type.getName(), gen, preset, p.hasSkyLight(), surface, -1, fog, 0.0F, respawn,
                                                handle(pc, mod));
            if (got == id) slopcraft.forge.client.Sky.probeCelestial(id, p);
            return got == id;
        } catch (Throwable t) {
            Host.fail(mod, "registering dimension " + id, t);
            return false;
        }
    }

    // ------------------------------------------------------------------ what the engine's names are for these

    private static int clamp(double v) { return Math.max(0, Math.min(255, (int) Math.round(v * 255.0))); }

    /** a method of vanilla's that the mod's own classes (below vanilla's and the layer's) declare */
    static boolean overrides(Class<?> cls, String srg, String mcp, Class<?>... params) {
        for (Class<?> c = cls; c != null && !c.getName().startsWith("net.minecraft.") && !c.getName().startsWith("slopcraft."); c = c.getSuperclass()) {
            for (String n : new String[] {srg, mcp}) {
                try { c.getDeclaredMethod(n, params); return true; } catch (NoSuchMethodException ignored) { /* the other */ }
            }
        }
        return false;
    }

    /* The nearest vanilla class above a mod's entity class, by the name vanilla's EntityList knows it by: the type
     * whose behaviour the engine runs underneath the mod's overrides. */
    private static final java.util.Set<ResourceLocation> JAVA_RENDER = new java.util.HashSet<>();

    /** the engine runs a mob as one of vanilla's; one that extends only vanilla's abstract classes (EntityMob,
     *  EntityAnimal, EntityFlying...) runs as the vanilla mob closest to what that class is: a monster as a husk (it
     *  hunts players and does not burn in daylight), an animal as a cow, a flying monster as a vex, an ambient
     *  creature as a bat, a water mob as a squid. Its own code still runs on top (onLivingUpdate, attributes), and
     *  its own Render draws it where it has one. A direct EntityLiving (Twilight Forest's multi-part hydra) stays a
     *  kind of its own. */
    static String fallbackBase(Class<?> cls) {
        for (Class<?> c = cls.getSuperclass(); c != null && c != Object.class; c = c.getSuperclass()) {
            if (!c.getName().startsWith("net.minecraft.")) continue;
            switch (c.getSimpleName()) {
                case "EntityMob": case "EntityGolem": return "husk";
                case "EntityFlying": return "vex";
                case "EntityAnimal": case "EntityCreature": case "EntityAgeable": case "EntityTameable": return "cow";
                case "EntityAmbientCreature": return "bat";
                case "EntityWaterMob": return "squid";
                default: return null;
            }
        }
        return null;
    }

    static String vanillaBase(Class<?> cls) {
        for (Class<?> c = cls.getSuperclass(); c != null && c != Object.class; c = c.getSuperclass()) {
            if (!c.getName().startsWith("net.minecraft.")) continue;
            @SuppressWarnings("unchecked")
            ResourceLocation rl = EntityList.getKey((Class<? extends Entity>) c);
            if (rl != null) return rl.getPath();
        }
        return null;
    }

    static String category(Class<?> cls) {
        if (net.minecraft.entity.monster.IMob.class.isAssignableFrom(cls)) return "monster";
        if (net.minecraft.entity.passive.EntityWaterMob.class.isAssignableFrom(cls)) return "water";
        if (net.minecraft.entity.passive.EntityAmbientCreature.class.isAssignableFrom(cls)) return "ambient";
        return "creature";
    }

    private static String tabName(CreativeTabs t, String mod, Map<CreativeTabs, String> tabs) {
        if (t == null) return "none";
        String label = t.getTabLabel();
        switch (label) {
            case "buildingBlocks": case "decorations": case "redstone": case "transportation": case "misc":
            case "food": case "tools": case "combat": case "brewing": return label;
            case "materials": return "misc";
            default:
                tabs.putIfAbsent(t, mod);
                return tabId(t);
        }
    }

    private static final Map<CreativeTabs, String> TAB_IDS = new IdentityHashMap<>();

    /** The engine's id for a mod's tab: its label when that is a valid id, or the label lower-cased with anything
     *  else made '_' ("twilightForest" -> "twilightforest"), made unique against vanilla's names and the other tabs.
     *  The title is still looked up by the label (itemGroup.<label>). */
    static String tabId(CreativeTabs t) {
        String id = TAB_IDS.get(t);
        if (id != null) return id;
        StringBuilder b = new StringBuilder();
        for (char c : t.getTabLabel().toCharArray()) {
            char l = Character.toLowerCase(c);
            b.append((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9') || l == '_' ? l : '_');
        }
        String base = b.length() == 0 ? "tab" : b.length() > 48 ? b.substring(0, 48) : b.toString();
        java.util.Set<String> taken = new java.util.HashSet<>(TAB_IDS.values());
        taken.addAll(java.util.Arrays.asList("buildingblocks", "decorations", "redstone", "transportation", "misc", "food",
                                             "tools", "combat", "brewing", "materials", "search", "none", "hotbar", "inventory"));
        id = base;
        for (int n = 2; taken.contains(id); n++) id = base + "_" + n;
        TAB_IDS.put(t, id);
        return id;
    }

    /** the block's own Material, one to one with the engine's (src/mods.c MATERIALS): the engine's world generator
     *  and physics read a Forge block by it as vanilla's code reads it (leaves are leaves, not plants) */
    private static final Object[][] MATERIALS = {
        {Material.AIR, "air"}, {Material.GRASS, "grass"}, {Material.GROUND, "ground"}, {Material.WOOD, "wood"},
        {Material.ROCK, "rock"}, {Material.IRON, "iron"}, {Material.ANVIL, "anvil"}, {Material.WATER, "water"},
        {Material.LAVA, "lava"}, {Material.LEAVES, "leaves"}, {Material.PLANTS, "plants"}, {Material.VINE, "vine"},
        {Material.SPONGE, "sponge"}, {Material.CLOTH, "cloth"}, {Material.FIRE, "fire"}, {Material.SAND, "sand"},
        {Material.CIRCUITS, "circuits"}, {Material.CARPET, "carpet"}, {Material.GLASS, "glass"},
        {Material.REDSTONE_LIGHT, "redstone_light"}, {Material.TNT, "tnt"}, {Material.CORAL, "coral"},
        {Material.ICE, "ice"}, {Material.PACKED_ICE, "packed_ice"}, {Material.SNOW, "snow"},
        {Material.CRAFTED_SNOW, "crafted_snow"}, {Material.CACTUS, "cactus"}, {Material.CLAY, "clay"},
        {Material.GOURD, "gourd"}, {Material.DRAGON_EGG, "dragon_egg"}, {Material.PORTAL, "portal"},
        {Material.CAKE, "cake"}, {Material.WEB, "web"}, {Material.PISTON, "piston"}, {Material.BARRIER, "barrier"},
        {Material.STRUCTURE_VOID, "structure_void"},
    };

    private static String materialName(Block b) {
        Material m;
        try { m = b.getDefaultState().getMaterial(); } catch (Throwable t) { return "rock"; }
        for (Object[] e : MATERIALS) if (e[0] == m) return (String) e[1];
        // a Material of the mod's own: a material of its own to the engine too (none of vanilla's, as Material
        // identity is what vanilla's checks compare), with the properties the mod gave it (src/mods.c)
        try {
            int push = m.getPushReaction().ordinal();
            return "~" + System.identityHashCode(m) + ":" + (m.isLiquid() ? 1 : 0) + (m.isSolid() ? 1 : 0) + (m.blocksLight() ? 1 : 0)
                   + (m.blocksMovement() ? 1 : 0) + (m.blocksMovement() && !m.isOpaque() ? 1 : 0) + (m.isToolNotRequired() ? 0 : 1)
                   + (m.isReplaceable() ? 1 : 0) + (m.isOpaque() ? 1 : 0) + push + (m.getCanBurn() ? 1 : 0);
        } catch (Throwable t) {
            return "rock";
        }
    }

    private static String soundName(Block b) {
        SoundType s;
        try { s = b.getSoundType(); } catch (Throwable t) { return "stone"; }
        if (s == SoundType.WOOD) return "wood";
        if (s == SoundType.GROUND) return "ground";
        if (s == SoundType.PLANT) return "plant";
        if (s == SoundType.METAL) return "metal";
        if (s == SoundType.GLASS) return "glass";
        if (s == SoundType.CLOTH) return "cloth";
        if (s == SoundType.SAND) return "sand";
        if (s == SoundType.SNOW) return "snow";
        if (s == SoundType.LADDER) return "ladder";
        if (s == SoundType.ANVIL) return "anvil";
        if (s == SoundType.SLIME) return "slime";
        return "stone";
    }

}
