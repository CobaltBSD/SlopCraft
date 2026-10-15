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

-- Forge's item kinds: a tool, a weapon, armour and food are fields of the registration, with an ItemPickaxe's,
-- ItemSword's, ItemArmor's and ItemFood's numbers (an iron ToolMaterial's / ArmorMaterial's where none is given). The
-- armour is drawn with textures/models/armor/copper_layer_1.png and _layer_2.png out of this mod's assets.

sc.items.register {
    name        = "copper_pickaxe",
    tool        = { type = "pickaxe", level = 2, efficiency = 5.0, damage = 1.5 },
    durability  = 200,
    repair      = "coppercraft:copper_ingot",
}

sc.items.register {
    name        = "copper_sword",
    tool        = { type = "sword", damage = 1.5 },
    durability  = 200,
    repair      = "coppercraft:copper_ingot",
}

sc.items.register {
    name        = "copper_helmet",
    armor       = { slot = "head", points = 2, texture = "copper" },
    repair      = "coppercraft:copper_ingot",
}

sc.items.register {
    name        = "copper_chestplate",
    armor       = { slot = "chest", points = 5, toughness = 0.5, texture = "copper" },
    repair      = "coppercraft:copper_ingot",
}

sc.items.register {
    name        = "copper_apple",
    food        = { hunger = 6, saturation = 0.8, always_edible = true },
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
    -- getLootTable: assets/loot_tables/entities/copper_golem.json, in the mod's own namespace
    loot_table    = "entities/copper_golem",
    -- the subclass's own processInteract: a copper ingot mends it, the way an iron ingot mends an iron golem in
    -- later versions. Returning true takes the click, so the golem's own interaction does not happen as well.
    on_interact   = function(golem, player, hand)
        local held = hand == "off_hand" and player.off_hand or player.main_hand
        if held ~= "coppercraft:copper_ingot" or golem.health >= 60 then return false end
        sc.entities.heal(golem.id, 15, golem.dimension)
        sc.command("clear " .. player.player .. " coppercraft:copper_ingot 0 1")
        sc.world.play_sound("minecraft:entity.irongolem.attack", golem.x, golem.y, golem.z, 1.0, 1.3, golem.dimension)
        return true
    end,
    -- attackEntityFrom: copper does not burn, so fire and lava leave it alone; nil keeps vanilla's damage
    on_hurt       = function(golem, source, amount)
        if source.damage_type == "inFire" or source.damage_type == "onFire" or source.damage_type == "lava" then
            return false
        end
    end,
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

-- ---------------------------------------------------------------- beyond the registries
--
-- The rest of what a Forge mod of this size does, in the same order a Forge mod does it: ore dictionary names
-- and recipes that use them (OreDictionary, GameRegistry.addShapedRecipe, addSmelting), ore in the world
-- (an IWorldGenerator), a setting in config/coppercraft.cfg (Configuration), a command (CommandBase), and a few
-- listeners on the event bus.

sc.oredict.register("ingotCopper", "coppercraft:copper_ingot")
sc.oredict.register("oreCopper", "coppercraft:copper_ore")

sc.recipes.shaped {
    result  = "coppercraft:copper_wand",
    pattern = { "  I", " S ", "S  " },
    key     = { I = "ore:ingotCopper", S = "minecraft:stick" },
}
sc.recipes.smelting { input = "ore:oreCopper", output = "coppercraft:copper_ingot", xp = 0.7 }

-- ore veins in the overworld, as many per chunk as the config file says (10 until someone edits it)
sc.worldgen.ore {
    block = "coppercraft:copper_ore",
    min_y = 0, max_y = 64,
    veins = sc.config.get("ore_veins_per_chunk", 10),
    size  = 8,
}

-- /copper: a few things a mod's command does with the world
sc.commands.register {
    name = "copper",
    usage = "/copper <golem|count|ore|give|ping>",
    permission = 2,
    run = function(ctx)
        local what = ctx.args[1]
        if what == "golem" then
            local g = sc.entities.spawn("coppercraft:copper_golem", ctx.x + 2, ctx.y, ctx.z)
            return ("a copper golem (%d) with %d health"):format(g.id, g.health)
        elseif what == "count" then
            return ("%d copper golem(s) within 64 blocks"):format(#sc.entities.near(ctx.x, ctx.y, ctx.z, 64, "coppercraft:copper_golem"))
        elseif what == "ore" then
            -- the copper ore in the chunk the sender stands in
            local n, cx, cz = 0, math.floor(ctx.x / 16) * 16, math.floor(ctx.z / 16) * 16
            for x = cx, cx + 15 do for z = cz, cz + 15 do for y = 1, 70 do
                if sc.world.get_block(x, y, z) == "coppercraft:copper_ore" then n = n + 1 end
            end end end
            local biome = sc.world.biome(ctx.x, ctx.z)
            return ("%d copper ore in this chunk (%s)"):format(n, biome)
        elseif what == "give" and ctx.player then
            sc.players.give(ctx.player, "coppercraft:copper_ingot", 16)
            return "16 copper ingots"
        elseif what == "ping" and ctx.player then
            sc.net.send_to_player(ctx.player, "hello", "ping")
            return "sent"
        end
        return false
    end,
}

-- a round trip over the mod's own channel: the server's ping reaches the client, whose pong comes back
sc.net.register("hello", function(msg)
    if msg.remote then
        sc.log("the client got " .. msg.data)
        sc.net.send_to_server("hello", "pong")
    else
        sc.log(("the server got %s from %s"):format(msg.data, msg.player))
    end
end)

-- a copper golem takes no fall damage; a crafted wand says so; a new player is welcomed after two seconds
sc.on("entity_hurt", function(e)
    if e.entity.type == "coppercraft:copper_golem" and e.damage_type == "fall" then e.cancelled = true end
end)
sc.on("item_crafted", function(e)
    if e.item == "coppercraft:copper_wand" then sc.players.message(e.player, "The wand hums in your hand.") end
end)
sc.on("player_join", function(e)
    local name = e.player
    sc.schedule(40, function() sc.players.message(name, "Coppercraft is loaded: try /copper") end)
end)

-- Forge's game events: copper ore mined with a copper pickaxe gives an extra ingot (HarvestDropsEvent), a creeper
-- also drops a copper ingot (LivingDropsEvent), and a player wearing the copper helmet falls half as hard
-- (LivingFallEvent)
sc.on("harvest_drops", function(e)
    if e.block == "coppercraft:copper_ore" and e.harvester then
        local p = sc.players.get(e.harvester)
        if p and p.held == "coppercraft:copper_pickaxe" then
            table.insert(e.drops, { item = "coppercraft:copper_ingot", count = 1 })
        end
    end
end)
sc.on("living_drops", function(e)
    if e.entity.type == "minecraft:creeper" then table.insert(e.drops, { item = "coppercraft:copper_ingot", count = 1 }) end
end)
sc.on("living_fall", function(e)
    if e.player then
        local inv = sc.players.inventory(e.player)
        if inv[39] and inv[39].item == "coppercraft:copper_helmet" then e.distance = e.distance / 2 end
    end
end)

-- ================================================================ what Forge has beyond its registries
--
-- The same features the Forge sample (java/testmods/coppercraft) has, through the Lua API: a block with states, a
-- tile entity that ticks, saves, syncs and draws, a key binding and a channel of the mod's own, drawing in the
-- world and on the HUD, a chunk generator of the mod's own for a dimension, a capability, and a coremod
-- (core.lua, named in mod.json) whose transformer rewrites the line below as this file loads.

local CORE_PATCHED = false  -- @coremod: core.lua turns this into true

-- ---------------------------------------------------------------- a block with states
--
-- A copper lamp that faces the player who placed it and turns on and off when used. Its two properties make
-- eight states, each a metadata value; no blockstate file is needed: the generated one turns "facing" as
-- vanilla's furnace does, and "textures" gives the lit variants their own texture.

sc.blocks.register {
    name       = "copper_lamp",
    texture    = "copper_lamp",
    hardness   = 1.5,
    sound      = "metal",
    material   = "iron",
    properties = { facing = "horizontal", lit = "bool" },
    default    = { facing = "north", lit = false },
    textures   = { ["lit=true"] = "copper_lamp_on" },
    on_place = function(ctx)
        -- BlockFurnace.getStateForPlacement: facing the player
        return { facing = ctx.facing_opposite, lit = false }
    end,
    on_activate = function(ctx)
        if not ctx.remote then
            local lit = ctx.state.lit == "true"
            sc.world.set_property(ctx.x, ctx.y, ctx.z, "lit", not lit)
        end
        return true
    end,
    -- a lit lamp powers the redstone next to it
    power = function(ctx) return ctx.state.lit == "true" and 15 or 0 end,
}

-- ---------------------------------------------------------------- a tile entity
--
-- The copper beacon counts the ticks it has been in the world (saved with the chunk), tells its clients every
-- second (tile:sync), and draws a spinning frame above itself on the client - Forge's ITickable TileEntity with
-- getUpdatePacket and a TileEntitySpecialRenderer.

sc.blocks.register {
    name     = "copper_beacon",
    texture  = "copper_beacon",
    hardness = 2.0,
    sound    = "metal",
    material = "iron",
    light    = 10,
}

sc.tiles.register {
    id     = "copper_beacon",
    blocks = { "coppercraft:copper_beacon" },
    on_load = function(tile)
        tile.data.ticks = tile.data.ticks or 0
    end,
    tick = function(tile)
        tile.data.ticks = tile.data.ticks + 1
        if tile.data.ticks % 20 == 0 then tile:sync() end
    end,
    on_sync = function(tile)
        tile.data.seen = (tile.data.seen or 0) + 1
    end,
    render = function(tile, draw)
        local t = (tile.data.ticks or 0) + draw.partial
        draw:push()
        draw:translate(0.5, 1.6 + math.sin(t / 10) * 0.1, 0.5)
        draw:rotate(t * 4 % 360, 0, 1, 0)
        draw:disable("texture")
        draw:disable("lighting")
        draw:line_width(2)
        draw:box(-0.25, -0.25, -0.25, 0.25, 0.25, 0.25, 0.3, 0.9, 0.75, 1)
        draw:enable("texture")
        draw:pop()
    end,
}

-- ---------------------------------------------------------------- a capability
--
-- Per player, kept with the world: how many pings each player has sent (Forge's @CapabilityInject and an
-- ICapabilitySerializable attached in AttachCapabilitiesEvent).

sc.capabilities.register {
    name    = "stats",
    default = { pings = 0 },
}

-- ---------------------------------------------------------------- a key binding and a channel
--
-- K pings the server over the mod's own plugin channel; the server counts it in the player's capability and
-- answers. Forge: ClientRegistry.registerKeyBinding and a SimpleNetworkWrapper.

local PING = sc.keys.register { name = "key.coppercraft.lua_ping", category = "key.categories.coppercraft", key = "K" }
local CHANNEL = sc.net.channel("cc_lua")
local last_pong = "none yet"

CHANNEL:on(function(msg)
    if msg.remote then
        last_pong = msg.data
        sc.log("the client got " .. msg.data)
    else
        local stats = sc.capabilities.get("coppercraft:stats", "player", msg.player)
        stats.pings = stats.pings + 1
        CHANNEL:send_to(msg.player, ("pong %d"):format(stats.pings))
    end
end)

sc.on("key_input", function(e)
    if PING:pressed() then CHANNEL:send_to_server("ping") end
end)

-- ---------------------------------------------------------------- drawing in the world and on the HUD
--
-- RenderWorldLastEvent: an outline round every copper beacon within 16 blocks, and a copper square over it lit by
-- the world's light map - full light at its top edge, the light of the beacon's own block at its bottom, as a
-- vertex's light coordinates make it (a glowing layer's EntityRenderer.enableLightmap and setLightmapTextureCoords).
-- RenderGameOverlayEvent: two lines of text in the corner.

sc.render.on("world", function(draw)
    local c = draw.camera
    local bx, by, bz = math.floor(c.x), math.floor(c.y), math.floor(c.z)
    local beacons = {}
    draw:disable("texture")
    draw:line_width(3)
    for dx = -16, 16 do for dz = -16, 16 do for dy = -6, 6 do
        local x, y, z = bx + dx, by + dy, bz + dz
        if sc.world.get_block(x, y, z) == "coppercraft:copper_beacon" then
            draw:box(x - c.x - 0.02, y - c.y - 0.02, z - c.z - 0.02, x - c.x + 1.02, y - c.y + 1.02, z - c.z + 1.02, 1, 0.55, 0.2, 1)
            beacons[#beacons + 1] = {x, y, z}
        end
    end end end
    draw:disable("cull")
    draw:lightmap(true)
    for _, b in ipairs(beacons) do
        local x, y, z = b[1] - c.x, b[2] - c.y + 1.5, b[3] - c.z + 0.5
        -- x, y, z, colour, then the light map's block and sky light (0..240)
        draw:draw("quads", "color light", {
            x,     y,     z, 0.72, 0.45, 0.2, 1, 0, 0,
            x,     y + 1, z, 0.72, 0.45, 0.2, 1, 240, 240,
            x + 1, y + 1, z, 0.72, 0.45, 0.2, 1, 240, 240,
            x + 1, y,     z, 0.72, 0.45, 0.2, 1, 0, 0})
    end
    draw:lightmap(false)
    draw:enable("cull")
    draw:enable("texture")
end)

sc.render.on("hud", function(draw)
    draw:rect(2, 2, 150, 20, 0x80000000)
    draw:text("Coppercraft (Lua): press K", 4, 3, 0xFFB87333)
    draw:text("last pong: " .. last_pong, 4, 12, 0xFFFFFFFF)
end)

-- ---------------------------------------------------------------- a chunk generator of the mod's own
--
-- The copper islands: stone capped with grass, floating over nothing, with copper ore through them and a copper
-- beacon on the highest point of every eighth chunk - the Forge sample's IChunkGenerator, in Lua.

local function island_height(x, z)
    return math.sin(x * 0.07) * math.cos(z * 0.06) * 9 + math.sin((x + z) * 0.031) * 6 - 3
end

sc.worldgen.generator("islands", {
    generate = function(chunk)
        for x = 0, 15 do for z = 0, 15 do
            local h = island_height(chunk.x * 16 + x, chunk.z * 16 + z)
            if h > 0 then
                local top, bottom = 80 + math.floor(h * 0.5), 80 - math.floor(h)
                chunk:fill(x, bottom, z, x, top - 3, z, "minecraft:stone")
                chunk:fill(x, top - 2, z, x, top - 1, z, "minecraft:dirt")
                chunk:set(x, top, z, "minecraft:grass")
                if top - 3 > bottom + 1 and (x * 31 + z * 13 + chunk.x) % 29 == 0 then
                    chunk:set(x, bottom + 1, z, "coppercraft:copper_ore")
                end
            end
            chunk:biome(x, z, 1)
        end end
    end,
    populate = function(ctx)
        if ctx.x % 8 ~= 0 or ctx.z % 8 ~= 0 then return end
        local x, z = ctx.x * 16 + 8, ctx.z * 16 + 8
        for y = 110, 60, -1 do
            if sc.world.get_block(x, y, z) == "minecraft:grass" then
                sc.world.set_block(x, y + 1, z, "coppercraft:copper_beacon")
                return
            end
        end
    end,
})

local ISLANDS = sc.dimensions.register {
    name            = "copper_islands",
    display_name    = "The Copper Islands",
    generator       = "custom",
    chunk_generator = "islands",
    sky_color       = 0x9AC8FF,
    respawn_here    = false,
}

-- /coppercore: what the parity features are doing; /coppercore islands travels to the islands
sc.commands.register {
    name = "coppercore",
    usage = "/coppercore [islands]",
    permission = 2,
    run = function(ctx)
        if ctx.args[1] == "islands" and ctx.player then
            -- land on the nearest island's grass (the generator's own height function says where), as the Forge
            -- sample's ITeleporter does, rather than over the void between them
            local px, pz = math.floor(ctx.x), math.floor(ctx.z)
            for r = 0, 96, 2 do for dx = -r, r, 2 do for dz = -r, r, 2 do
                if math.abs(dx) == r or math.abs(dz) == r then
                    local h = island_height(px + dx, pz + dz)
                    if h >= 2 then
                        sc.players.teleport(ctx.player, px + dx + 0.5, 80 + math.floor(h * 0.5) + 1, pz + dz + 0.5, ISLANDS)
                        return "to the copper islands"
                    end
                end
            end end end
            return "no island near here"
        end
        if ctx.args[1] == "beacon" then
            -- the tile entities within 4 blocks, and what they have saved
            local found = {}
            for dx = -4, 4 do for dy = -2, 2 do for dz = -4, 4 do
                local t = sc.tiles.get(math.floor(ctx.x) + dx, math.floor(ctx.y) + dy, math.floor(ctx.z) + dz)
                if t then found[#found + 1] = ("%s at %d,%d,%d: %d ticks"):format(t.id, t.x, t.y, t.z, t.data.ticks or 0) end
            end end end
            return #found > 0 and table.concat(found, "; ") or "no tile entity within 4 blocks"
        end
        local stats = ctx.player and sc.capabilities.get("coppercraft:stats", "player", ctx.player)
        return ("coremod patched: %s, islands dimension %d, pings sent: %d"):format(tostring(CORE_PATCHED), ISLANDS,
                                                                                   stats and stats.pings or 0)
    end,
}

sc.on("ready", function()
    sc.log(("parity features ready: coremod patched = %s, islands = dimension %d"):format(tostring(CORE_PATCHED), ISLANDS))
end)
