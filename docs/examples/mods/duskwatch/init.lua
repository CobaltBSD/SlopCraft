-- Duskwatch: the events and hooks a Forge mod gets from Forge's client, its terrain generator and FML, from Lua.
--
-- A dimension of endless dusk (a WorldProvider's sky, fog, sunrise and clock), the HUD and the camera changed while
-- the player is there (RenderGameOverlayEvent, EntityViewRenderEvent), lava lakes and trees left out of its terrain
-- (PopulateChunkEvent, DecorateBiomeEvent), a command with aliases and completion and a client command, JSON recipes
-- in assets/recipes with Forge's conditions, and FML's server lifecycle in the log.

-- WorldProvider: a fixed celestial angle (the sun held just past sunset), a full moon, a sky that darkens with
-- height, the sunrise glow on the fog kept (a pink one), and a sky renderer that draws a band of stars of its own.
local DUSK = sc.dimensions.register {
    name = "dusk",
    display_name = "The Dusklands",
    generator = "flat",
    flat_preset = "3;minecraft:bedrock,3*minecraft:stone,minecraft:grass;1;village",
    celestial_angle = 0.27,                  -- 0 is noon, 0.25 sunset: always a little after it
    moon_phase = 0,                          -- a full moon
    sky_color = function(f)                  -- getSkyColor: vanilla's colour, darker the higher the view
        local k = math.max(0.25, 1 - (f.y - 64) / 256)
        return f.sky[1] * k, f.sky[2] * k * 0.8, f.sky[3] * k
    end,
    sunrise_color = function(f) return { 0.9, 0.4, 0.6, 0.8 } end,   -- calcSunriseSunsetColors, every frame
    sky_renderer = function(draw)            -- IRenderHandler: the sky dome is the mod's
        draw:disable("texture")
        draw:enable("blend")
        draw:color(1, 0.8, 0.9, 0.6)
        for i = 0, 63 do
            local a = i / 64 * math.pi * 2
            local x, z, y = math.cos(a) * 90, math.sin(a) * 90, 20 + (i % 5) * 4
            draw:draw("quads", "position", { x, y, z, x + 1, y, z, x + 1, y + 1, z, x, y + 1, z })
        end
        draw:enable("texture")
    end,
}

local function here(e) return e.dimension == sc.dimensions.id("dusk") end

-- RenderGameOverlayEvent.Pre: in the Dusklands the vignette and the air bubbles are not drawn, and the boss bars
-- neither (it is a quiet place).
sc.on("render_overlay_pre", function(e)
    if (e.element == "vignette" or e.element == "air" or e.element == "bosshealth") and DUSK_HERE then
        e.cancelled = true
    end
end)

-- PlayerTickEvent on the client: whether the player is in the Dusklands, for the client's events above and below
sc.on("player_tick", function(e)
    if e.side == "client" and e.phase == "end" then DUSK_HERE = here(e) end
end)

-- EntityViewRenderEvent: violet fog, a slow tilt of the camera, a narrower view
sc.on("fog_colors", function(e)
    if not DUSK_HERE then return end
    e.red, e.green, e.blue = e.red * 0.8 + 0.15, e.green * 0.6, e.blue * 0.9 + 0.1
end)
sc.on("camera_setup", function(e)
    if DUSK_HERE then e.roll = math.sin(os.clock()) * 1.5 end
end)
sc.on("fov_modifier", function(e)
    if DUSK_HERE then e.fov = e.fov * 0.95 end
end)

-- The terrain events, on the server: no lava lakes and no trees in the Dusklands, everything else as vanilla's
sc.on("populate", function(e)
    if here(e) and (e.kind == "lava" or e.kind == "lake") then e.result = "deny" end
end)
sc.on("decorate", function(e)
    if here(e) and e.kind == "tree" then e.result = "deny" end
end)
sc.on("biome_grass_color", function(e)   -- BiomeEvent.GetGrassColor: a greyer green everywhere
    local c = e.original
    local r, g, b = math.floor(c / 65536) % 256, math.floor(c / 256) % 256, c % 256
    local grey = math.floor((r + g + b) / 3)
    e.color = math.floor((r + grey) / 2) * 65536 + math.floor((g + grey) / 2) * 256 + math.floor((b + grey) / 2)
end)

-- FML's server lifecycle, in order
for _, phase in ipairs({ "server_about_to_start", "server_starting", "server_start", "server_stop", "server_stopped" }) do
    sc.on(phase, function(e) sc.log(phase) end)
end

-- A command with aliases and completion, and a client command
sc.commands.register {
    name = "duskwatch", aliases = { "dw" }, usage = "/duskwatch <go|home>", permission = 0,
    complete = function(ctx) return { "go", "home" } end,
    run = function(ctx)
        if not ctx.player then return "only a player can travel" end
        if ctx.args[1] == "go" then sc.player.change_dimension("dusk")
        elseif ctx.args[1] == "home" then sc.player.change_dimension(0)
        else return false end
        return true
    end,
}
sc.commands.register {
    name = "dusksky", client = true,             -- ClientCommandHandler: never sent to the server
    run = function(ctx) sc.chat("the Dusklands are dimension " .. tostring(sc.dimensions.id("dusk"))) end,
}

-- Recipes: assets/recipes has two JSON recipes (one only while blockguard is loaded) and its _constants.json; here
-- a recipe of the mod's own kind: any three glass blocks in a row give tinted glass with a name in its NBT.
sc.recipes.custom {
    name = "dusk_glass",
    matches = function(g)
        local n = 0
        for i = 1, g.width * g.height do
            if g[i].item == "minecraft:glass" then n = n + 1 elseif g[i].count > 0 then return false end
        end
        return n == 3
    end,
    result = function(g)
        return { item = "minecraft:stained_glass", damage = 10, count = 3, nbt = { display = { Name = "Dusk Glass" } } }
    end,
}

sc.on("ready", function() sc.log("the Dusklands are dimension " .. tostring(DUSK)) end)
