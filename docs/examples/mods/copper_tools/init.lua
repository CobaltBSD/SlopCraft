-- Copper Tools depends on Example Mod, so it loads after it and can name its items.
--
-- "blockguard?" in mod.json is an optional dependency: it only orders the load, it is not required to be there.

sc.blocks.register {
    name         = "copper_lamp",
    display_name = "Copper Lamp",
    texture      = "copper_lamp",
    hardness     = 0.3,
    resistance   = 1.5,
    light        = 15,                       -- a full-brightness light source
    sound        = "glass",
    material     = "glass",
    drops        = "examplemod:copper_ingot",
    drop_count   = 2,
    -- The other half of the creative model: instead of a tab of its own, this one joins a vanilla tab and shows
    -- up at the end of it, after vanilla's own decorations. The names are vanilla's: buildingBlocks,
    -- decorations, redstone, transportation, misc, food, tools, combat, brewing.
    creative_tab = "decorations",
}

sc.on("ready", function()
    sc.log("loaded after examplemod, and drops its ingots")
end)
