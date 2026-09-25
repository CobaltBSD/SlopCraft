-- Coppercraft: one mod that uses all four of the registries - items and blocks, a mob, a dimension, a screen.
--
-- It is deliberately the same shape a Forge mod of this size has: a creative tab, a couple of registrations in
-- preInit, a mob that borrows a vanilla renderer, a WorldProvider-ish dimension that picks one of the engine's
-- generators, and an IGuiHandler screen opened from an item.

sc.creative.tab {
    name         = "coppercraft",
    display_name = "Coppercraft",
    icon         = "coppercraft:copper_ingot",
}

-- ---------------------------------------------------------------- items and blocks

sc.items.register {
    name      = "copper_ingot",
    texture   = "copper_ingot",
    max_stack = 64,
}

sc.blocks.register {
    name       = "copper_ore",
    texture    = "copper_ore",
    hardness   = 3.0,
    resistance = 15.0,
    sound      = "stone",
    material   = "rock",
    drops      = "coppercraft:copper_ingot",
    drop_count = 2,
}

-- ---------------------------------------------------------------- a mob
--
-- base is the vanilla type whose behaviour it starts from: the golem walks, defends itself and is attacked by
-- the same things an iron golem is. model is the one whose renderer it borrows, and texture re-skins that
-- borrowed model without touching the mob it was borrowed from.

sc.entities.register {
    name          = "copper_golem",
    display_name  = "Copper Golem",
    base          = "villager_golem",
    model         = "villager_golem",
    texture       = "coppercraft/copper_golem",
    category      = "creature",
    width         = 1.4,
    height        = 2.7,
    health        = 60,
    speed         = 0.28,
    attack_damage = 9,
    egg_primary   = 0xB87333,
    egg_secondary = 0x4E9A70,
}

-- ---------------------------------------------------------------- a dimension
--
-- The id comes back from the call so nothing has to hard-code one; ids are handed out from 2 upwards, beside the
-- nether's -1 and the end's 1, and the chunks land in DIM<id> exactly as vanilla's do.

local COPPER_DIM = sc.dimensions.register {
    name             = "copper_flats",
    display_name     = "The Copper Flats",
    generator        = "flat",
    flat_preset      = "3;minecraft:bedrock,2*minecraft:stone,minecraft:sandstone;2",
    has_sky          = true,
    sky_color        = 0xB87333,
    light_brightness = 0.05,
    respawn_here     = false,
}

-- ---------------------------------------------------------------- a screen
--
-- Three rows of slots the mod owns. on_click runs after a slot changes, which is where a Forge mod would do the
-- work of a machine - this one just says what happened.

sc.gui.register {
    name  = "forge",
    title = "Copper Forge",
    rows  = 3,
    on_click = function()
        sc.log("the copper forge was rearranged")
    end,
}

-- ---------------------------------------------------------------- the wand that ties them together
--
-- Right-click a block: opens the forge. Sneak-right-click: travels to the copper flats and back.

sc.items.register {
    name         = "copper_wand",
    texture      = "copper_wand",
    max_stack    = 1,
    creative_tab = "coppercraft",
    on_use_block = function(e)
        -- Called twice for one click, on the client and then on the server, exactly as a Forge item's
        -- onItemUse is. e.remote is World.isRemote: guard on it or everything with a side effect happens
        -- twice. The screen belongs to the client; the travel belongs to the server.
        if e.sneaking then
            if not e.remote then
                sc.player.change_dimension(e.dimension == COPPER_DIM and 0 or COPPER_DIM)
            end
        elseif e.remote then
            sc.gui.open("forge")
        end
        return true
    end,
}

sc.on("ready", function()
    sc.log(("%s ready: dimension %d, a golem, a forge and a wand"):format(MODID, COPPER_DIM))
end)
