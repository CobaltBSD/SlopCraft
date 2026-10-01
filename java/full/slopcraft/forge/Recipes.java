/* Recipes - the Forge recipe book answering the engine's crafting grid and furnaces (src/crafting.h
 * CraftingModHooks, src/forge/forge_bridge.c).
 *
 * The engine matches its own recipes (vanilla's JSON ones) first; a grid none of them matches is asked here, where
 * CraftingManager.findMatchingRecipe runs over Forge's recipe registry as a crafting table would: the mod's IRecipe
 * decides (IndustrialCraft's recipes keep a battery's charge, take ore dictionary names, damage a tool that stays
 * in the grid), and its getCraftingResult and getRemainingItems are what the grid gives and keeps.
 * Smelting is FurnaceRecipes (GameRegistry.addSmelting), fuel ForgeEventFactory.getItemBurnTime and the
 * IFuelHandlers (TileEntityFurnace.getItemBurnTime's order). Stacks cross as NBT. */
package slopcraft.forge;

import net.minecraft.entity.player.EntityPlayer;
import net.minecraft.inventory.Container;
import net.minecraft.inventory.InventoryCrafting;
import net.minecraft.item.ItemStack;
import net.minecraft.item.crafting.CraftingManager;
import net.minecraft.item.crafting.FurnaceRecipes;
import net.minecraft.item.crafting.IRecipe;
import net.minecraft.util.NonNullList;
import net.minecraft.world.World;

public final class Recipes {
    private Recipes() {}

    private static final java.util.Set<String> FAILED = new java.util.HashSet<>();

    private static void failed(String what, Throwable t) {
        if (FAILED.add(what + t.getClass().getName())) { Host.log(1, "forge: " + what + " failed: " + t); Host.logThrowable(t); }
    }

    /** the crafting grid's container: vanilla's InventoryCrafting tells it of every change, which matters to nobody here */
    private static final class Grid extends Container {
        @Override public boolean canInteractWith(EntityPlayer playerIn) { return true; }
        @Override public void onCraftMatrixChanged(net.minecraft.inventory.IInventory inventoryIn) {}
    }

    /** the world a recipe is matched in: the server's when there is one, else the client's */
    private static World world() {
        int[] dims = Engine.serverDims();
        if (dims != null && dims.length > 0) return Peers.world(0, false);
        int[] cp = Engine.clientPlayer();
        return Peers.world(cp == null ? 0 : cp[1], true);
    }

    /** {result, then w*h remaining stacks when asked for} - or null when no recipe matches */
    static byte[][] craft(byte[][] grid, int w, int h, boolean remaining) {
        try {
            InventoryCrafting inv = new InventoryCrafting(new Grid(), w, h);
            for (int i = 0; i < w * h && i < grid.length; i++) inv.setInventorySlotContents(i, Bridge.stackFromNbt(grid[i]));
            World world = world();
            IRecipe r = CraftingManager.findMatchingRecipe(inv, world);
            if (r == null) return null;
            ItemStack out = r.getCraftingResult(inv);
            if (out == null || out.isEmpty()) return null;
            byte[][] res = new byte[remaining ? 1 + w * h : 1][];
            res[0] = Bridge.stackToNbt(out);
            if (remaining) {
                NonNullList<ItemStack> rem = r.getRemainingItems(inv);
                for (int i = 0; i < w * h; i++) res[1 + i] = Bridge.stackToNbt(i < rem.size() ? rem.get(i) : ItemStack.EMPTY);
            }
            return res;
        } catch (Throwable t) {
            failed("a Forge recipe", t);
            return null;
        }
    }

    static byte[] smelt(byte[] in) {
        ItemStack s = Bridge.stackFromNbt(in);
        if (s.isEmpty()) return new byte[0];
        try {
            ItemStack out = FurnaceRecipes.instance().getSmeltingResult(s);
            return Bridge.stackToNbt(out == null ? ItemStack.EMPTY : out.copy());
        } catch (Throwable t) { failed("FurnaceRecipes.getSmeltingResult", t); return new byte[0]; }
    }

    /** the experience a smelted stack gives; -1 when no Forge recipe makes it */
    static float smeltXp(byte[] out) {
        ItemStack s = Bridge.stackFromNbt(out);
        if (s.isEmpty()) return -1.0F;
        try {
            float item = s.getItem().getSmeltingExperience(s);
            if (item != -1.0F) return item;
            for (java.util.Map.Entry<ItemStack, ItemStack> e : FurnaceRecipes.instance().getSmeltingList().entrySet())
                if (e.getValue().getItem() == s.getItem() && (e.getValue().getMetadata() == 32767 || e.getValue().getMetadata() == s.getMetadata()))
                    return FurnaceRecipes.instance().getSmeltingExperience(s);
            return -1.0F;
        } catch (Throwable t) { failed("FurnaceRecipes.getSmeltingExperience", t); return -1.0F; }
    }

    /** TileEntityFurnace.getItemBurnTime's Forge half: the item's and the event's answer, then the fuel handlers; -1 none */
    static int burnTime(byte[] stack) {
        ItemStack s = Bridge.stackFromNbt(stack);
        if (s.isEmpty()) return -1;
        try {
            int t = net.minecraftforge.event.ForgeEventFactory.getItemBurnTime(s);
            if (t >= 0) return t;
            int f = net.minecraftforge.fml.common.registry.GameRegistry.getFuelValue(s);
            return f > 0 ? f : -1;
        } catch (Throwable t) { failed("the burn time of " + s.getItem().getRegistryName(), t); return -1; }
    }

    /* ------------------------------------------------------------------ the Lua mods' crafting recipes
     * Each stands in Forge's recipe registry as an IRecipe of its own (Registrar reads them from the engine, the
     * "R" lines), after the Forge mods' recipes have been registered: a Forge mod's lookup
     * (CraftingManager.findMatchingRecipe, a crafting machine, an automatic crafter) finds it, and a recipe viewer
     * listing the registry shows it with its ingredients (an "ore:" one as the OreIngredient it is) and its output.
     * Matching and the result are the engine's, for that one recipe - the same answer the engine's crafting grid
     * gives. */

    /** grid -> the engine's result for recipe index, EMPTY when it does not match */
    private static ItemStack luaCraft(int index, InventoryCrafting inv) {
        int w = inv.getWidth(), h = inv.getHeight();
        byte[][] grid = new byte[w * h][];
        for (int i = 0; i < w * h; i++) grid[i] = Bridge.stackToNbt(inv.getStackInSlot(i));
        try {
            byte[] r = Engine.nLuaRecipeCraft(index, grid, w, h);
            return r == null || r.length == 0 ? ItemStack.EMPTY : Bridge.stackFromNbt(r);
        } catch (Throwable t) { failed("a Lua recipe", t); return ItemStack.EMPTY; }
    }

    private abstract static class LuaRecipe extends net.minecraftforge.registries.IForgeRegistryEntry.Impl<IRecipe> implements IRecipe {
        final int index;
        final ItemStack output;
        final NonNullList<net.minecraft.item.crafting.Ingredient> ingredients;
        LuaRecipe(int index, ItemStack output, NonNullList<net.minecraft.item.crafting.Ingredient> ingredients) {
            this.index = index; this.output = output; this.ingredients = ingredients;
        }
        @Override public boolean matches(InventoryCrafting inv, World worldIn) { return !luaCraft(index, inv).isEmpty(); }
        @Override public ItemStack getCraftingResult(InventoryCrafting inv) { return luaCraft(index, inv); }
        @Override public ItemStack getRecipeOutput() { return output; }
        @Override public NonNullList<net.minecraft.item.crafting.Ingredient> getIngredients() { return ingredients; }
        @Override public String getGroup() { return ""; }
    }

    static final class LuaShaped extends LuaRecipe implements net.minecraftforge.common.crafting.IShapedRecipe {
        final int width, height;
        LuaShaped(int index, ItemStack output, NonNullList<net.minecraft.item.crafting.Ingredient> ingredients, int width, int height) {
            super(index, output, ingredients); this.width = width; this.height = height;
        }
        @Override public boolean canFit(int w, int h) { return w >= width && h >= height; }
        @Override public int getRecipeWidth() { return width; }
        @Override public int getRecipeHeight() { return height; }
    }

    static final class LuaShapeless extends LuaRecipe {
        LuaShapeless(int index, ItemStack output, NonNullList<net.minecraft.item.crafting.Ingredient> ingredients) {
            super(index, output, ingredients);
        }
        @Override public boolean canFit(int w, int h) { return w * h >= ingredients.size(); }
    }

    /** one cell of a Lua recipe as the Ingredient it is: "" nothing, "ore:name" an OreIngredient, else the item
     *  ("mod:name", any metadata; "mod:name@meta", that one) */
    private static net.minecraft.item.crafting.Ingredient ingredient(String spec) {
        if (spec.isEmpty()) return net.minecraft.item.crafting.Ingredient.EMPTY;
        if (spec.startsWith("ore:")) return new net.minecraftforge.oredict.OreIngredient(spec.substring(4));
        ItemStack s = Registrar.engineStack(spec, 1, true);
        if (s == null) throw new IllegalArgumentException("no item " + spec);
        return net.minecraft.item.crafting.Ingredient.fromStacks(s);
    }

    /** Loader.initializeMods' CraftingHelper.loadRecipes, before the Register<IRecipe> event: Forge's condition,
     *  ingredient and recipe factories, then every mod's _factories.json and its JSON recipes
     *  (assets/<modid>/recipes, with their conditions and _constants.json), registered as the IRecipe objects Forge
     *  makes of them. Vanilla's own are in the registry already: Bootstrap.register's CraftingManager.init read
     *  assets/minecraft/recipes off the class path (the client jar's resources), as it does under Forge. */
    static void loadJson() {
        net.minecraftforge.fml.common.Loader loader = net.minecraftforge.fml.common.Loader.instance();
        try {
            net.minecraftforge.common.crafting.CraftingHelper.init();
            java.lang.reflect.Method factories = net.minecraftforge.common.crafting.CraftingHelper.class.getDeclaredMethod("loadFactories", net.minecraftforge.fml.common.ModContainer.class);
            java.lang.reflect.Method recipes = net.minecraftforge.common.crafting.CraftingHelper.class.getDeclaredMethod("loadRecipes", net.minecraftforge.fml.common.ModContainer.class);
            factories.setAccessible(true);
            recipes.setAccessible(true);
            loader.setActiveModContainer(null);
            for (net.minecraftforge.fml.common.ModContainer m : loader.getActiveModList()) {
                try { factories.invoke(null, m); } catch (Throwable t) { failed("loading " + m.getModId() + "'s recipe factories", t); }
            }
            for (net.minecraftforge.fml.common.ModContainer m : loader.getActiveModList()) {
                try { recipes.invoke(null, m); } catch (Throwable t) { failed("loading " + m.getModId() + "'s recipes", t); }
            }
        } catch (Throwable t) {
            failed("CraftingHelper.loadRecipes", t);
        } finally {
            loader.setActiveModContainer(null);
        }
    }

    /** how many recipes Forge's registry holds, by namespace */
    static void report() {
        java.util.Map<String, Integer> by = new java.util.TreeMap<>();
        for (net.minecraft.util.ResourceLocation rl : net.minecraftforge.fml.common.registry.ForgeRegistries.RECIPES.getKeys())
            by.merge(rl.getNamespace(), 1, Integer::sum);
        Host.log(0, "forge: recipe registry: " + by);
    }

    /** R  index shaped w h result count cell... (forge_ext.c n_lua_registry), into Forge's recipe registry */
    static void registerLua(java.util.List<String[]> lines) {
        int n = 0;
        for (String[] f : lines) {
            try {
                int index = Integer.parseInt(f[1]);
                boolean shaped = !"0".equals(f[2]);
                int w = Integer.parseInt(f[3]), h = Integer.parseInt(f[4]);
                ItemStack out = Registrar.engineStack(f[5], Integer.parseInt(f[6]), false);
                if (out == null) throw new IllegalArgumentException("no item " + f[5]);
                NonNullList<net.minecraft.item.crafting.Ingredient> ings = NonNullList.create();
                for (int k = 7; k < f.length; k++) ings.add(ingredient(f[k]));
                LuaRecipe r = shaped ? new LuaShaped(index, out, ings, w, h) : new LuaShapeless(index, out, ings);
                // named as the engine names it: after its result, numbered when that name is taken
                String spec = f[5].indexOf('@') < 0 ? f[5] : f[5].substring(0, f[5].indexOf('@'));
                net.minecraft.util.ResourceLocation base = new net.minecraft.util.ResourceLocation(spec), rl = base;
                for (int k = 2; net.minecraftforge.fml.common.registry.ForgeRegistries.RECIPES.containsKey(rl); k++)
                    rl = new net.minecraft.util.ResourceLocation(base.getNamespace(), base.getPath() + "_" + k);
                EngineThings.name(r, rl);
                net.minecraftforge.fml.common.registry.ForgeRegistries.RECIPES.register(r);
                n++;
            } catch (Throwable t) {
                Host.log(1, "forge: the Lua crafting recipe for " + (f.length > 5 ? f[5] : "?") + " has no stand-in in Forge's registry: " + t);
            }
        }
        if (n > 0) Host.log(0, "forge: " + n + " crafting recipe(s) of the Lua mods in Forge's recipe registry");
    }
}
