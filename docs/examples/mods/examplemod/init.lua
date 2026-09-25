-- Example Mod: one block and one item.
--
-- Everything a block needs is in this table. The texture is assets/textures/blocks/copper_block.png; the
-- blockstate, the block model and the item model are generated from it, so a block that is an ordinary cube
-- does not have to ship three JSON files that say nothing.

-- A creative tab of this mod's own, like Forge's new CreativeTabs(MODID). It has to be declared before anything
-- names it, and everything this mod registers lands on it, because an item that names no creative_tab goes to
-- its own mod's tab. Without this call the tab would still exist - it would just be titled "Example Mod" from
-- mod.json and take the first item registered as its icon; all this adds is the title and the icon.
--
-- The tab is on page 2 of the creative menu: the twelve vanilla tabs fill page 1 and the < > buttons above the
-- window turn the page. Whatever tab an item is on, the search tab finds it.
sc.creative.tab {
    name         = "examplemod",              -- the default: the mod's own id
    display_name = "Example Mod",
    icon         = "examplemod:copper_block",
}

sc.blocks.register {
    name         = "copper_block",
    display_name = "Block of Copper",       -- also in assets/lang/en_us.lang, which wins over this
    texture      = "copper_block",
    hardness     = 3.0,
    resistance   = 30.0,
    sound        = "metal",
    material     = "iron",
    drops        = "examplemod:copper_ingot",
    drop_count   = 4,
    -- no creative_tab: "examplemod", the tab declared above. "buildingBlocks" (or any other vanilla tab name)
    -- would put it at the end of that vanilla tab instead, and "none" would keep it out of creative entirely,
    -- which is what a Forge item with no setCreativeTab does.
}

-- An item with a use behaviour. on_use_block runs when the player right-clicks a block with it held; returning
-- true means "handled", exactly like vanilla's EnumActionResult.SUCCESS.

sc.items.register {
    name         = "copper_ingot",
    display_name = "Copper Ingot",
    texture      = "copper_ingot",
    max_stack    = 64,
    creative_tab = "examplemod",              -- spelled out here; the block above leaves it to the default
    on_use_block = function(e)
        -- put a glowstone block on top of whatever was clicked
        sc.world.set_block(e.x, e.y + 1, e.z, "minecraft:glowstone")
        sc.log(("copper ingot lit up %d %d %d"):format(e.x, e.y + 1, e.z))
        return true
    end,
}

sc.on("ready", function()
    sc.log("ready: " .. MODID .. " is running on Minecraft " .. sc.mc_version)
end)
