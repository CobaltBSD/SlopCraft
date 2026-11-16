-- Copperflow: Forge's systems from Lua (manual, chapter 19, "Forge's systems"). A fluid of its own, molten iron, with
-- its block and its bucket; a smelter that melts iron ingots into a tank, with a screen of its own - the furnace's
-- background, a flame and an arrow that follow the machine, and a button - and that pours a bucket out of the tank;
-- and a chunk loader that keeps its chunk loaded, through ForgeChunkManager's tickets, across restarts.

------------------------------------------------------------------------ the fluid
-- FluidRegistry.registerFluid with a BlockFluidClassic and a bucket. Its textures are vanilla's lava, tinted.
local MOLTEN = sc.fluids.register {
    name = "molten_iron", still = "blocks/lava_still", flowing = "blocks/lava_flow",
    density = 3000, viscosity = 6000, temperature = 1800, luminosity = 12, color = 0xFFD8D8D8,
    display_name = "Molten Iron",
    block = { kind = "classic", quanta = 4, material = "lava" },
    bucket = true,
}

------------------------------------------------------------------------ the smelter
sc.blocks.register {
    name = "smelter", display_name = "Smelter", material = "iron", hardness = 3.5, texture = "smelter",
    on_activate = function(ctx)
        if not ctx.remote then sc.gui.open("smelter", ctx.player, ctx.x, ctx.y, ctx.z) end
        return true
    end,
}

local MB_PER_INGOT, COOK_TIME, BURN_TIME = 144, 100, 800

-- slots: 0 the ingots, 1 the fuel, 2 the bucket (empty in, full out)
sc.tiles.register {
    id = "smelter", blocks = { "copperflow:smelter" },
    inventory = { size = 3, drop_on_break = true,
                  valid = function(tile, slot, stack)
                      if slot == 0 then return stack.item == "minecraft:iron_ingot" end
                      if slot == 1 then return stack.item == "minecraft:coal" end
                      return stack.item == "minecraft:bucket"
                  end },
    on_load = function(tile)
        tile.data.tank = tile.data.tank or {}
        tile.data.burn, tile.data.cook = tile.data.burn or 0, tile.data.cook or 0
    end,
    -- the IFluidHandler capability: pipes and FluidUtil reach the tank from every side
    fluid_handler = function(tile) return sc.fluids.tank(8000, tile.data.tank) end,
    tick = function(tile)
        local d = tile.data
        local tank = sc.fluids.tank(8000, d.tank)
        local ingot, fuel = tile:get_item(0), tile:get_item(1)
        local room = tank:fill(sc.fluids.stack(MOLTEN, MB_PER_INGOT), false) == MB_PER_INGOT
        if d.burn > 0 then d.burn = d.burn - 1 end
        if ingot and room and d.running ~= false then
            if d.burn == 0 and fuel then
                tile:extract(1, 1)
                d.burn, d.burn_max = BURN_TIME, BURN_TIME
            end
            if d.burn > 0 then
                d.cook = d.cook + 1
                if d.cook >= COOK_TIME then
                    d.cook = 0
                    tile:extract(0, 1)
                    tank:fill(sc.fluids.stack(MOLTEN, MB_PER_INGOT), true)
                end
            end
        else
            d.cook = 0
        end
        -- FluidUtil.tryFillContainer: an empty bucket in slot 2 comes back full
        local bucket = tile:get_item(2)
        if bucket and bucket.item == "minecraft:bucket" and tank:amount() >= 1000 then
            local full = sc.fluids.util.try_fill_container({ item = "minecraft:bucket", count = 1 }, tank, 1000, nil, true)
            if full then tile:set_item(2, full) end
        end
        tile:mark_dirty()
    end,
}

-- the screen: vanilla's furnace background, the flame (14x14 at 56,36) and the arrow (24x17 at 79,34) cut out of it
local FURNACE = "minecraft:textures/gui/container/furnace.png"
local function blit(draw, x, y, u, v, w, h)
    draw:color(1, 1, 1, 1)
    draw:bind(FURNACE)
    draw:draw("quads", "tex", { x, y + h, 0, u / 256, (v + h) / 256, x + w, y + h, 0, (u + w) / 256, (v + h) / 256,
                                x + w, y, 0, (u + w) / 256, v / 256, x, y, 0, u / 256, v / 256 })
end

sc.gui.container {
    name = "smelter", title = "Smelter", background = FURNACE,
    slots = {
        { x = 56, y = 17 },                       -- the ingots
        { x = 56, y = 53 },                       -- the fuel
        { x = 116, y = 35, limit = 1 },           -- the bucket
    },
    -- shift-click: out of the machine into the player's inventory, the player's ingots and coal into their slots
    transfer = function(ctx, slot, own)
        if slot <= own then return { { own + 1, own + 36, true } } end
        return { { 1, 2 }, { 3, 3 } }
    end,
    -- detectAndSendChanges: what the client draws the flame and the arrow from
    data = function(ctx)
        local t = sc.tiles.get(ctx.x, ctx.y, ctx.z, ctx.dimension)
        if not t then return { 0, 1, 0, 0 } end
        local tank = sc.fluids.tank(8000, t.data.tank)
        return { t.data.burn or 0, t.data.burn_max or 1, t.data.cook or 0, tank:amount() }
    end,
    draw = function(gui, draw)
        local burn, burn_max, cook, amount = gui.data[1] or 0, gui.data[2] or 1, gui.data[3] or 0, gui.data[4] or 0
        if burn > 0 then
            local h = math.floor(burn * 13 / math.max(burn_max, 1)) + 1
            blit(draw, gui.left + 56, gui.top + 36 + 14 - h, 176, 14 - h, 14, h)
        end
        local w = math.floor(cook * 24 / COOK_TIME)
        if w > 0 then blit(draw, gui.left + 79, gui.top + 34, 176, 14, w, 17) end
        -- the tank's level, a bar beside the bucket
        local level = math.floor(amount * 52 / 8000)
        draw:rect(gui.left + 152, gui.top + 17, 12, 52, 0xFF202020)
        draw:rect(gui.left + 152, gui.top + 17 + 52 - level, 12, level, 0xFFD8A060)
    end,
    draw_fg = function(gui, draw)
        draw:text(("%d mB"):format(gui.data[4] or 0), 100, 60, 0xFF404040, false)
    end,
    buttons = { { id = 0, x = 8, y = 56, w = 40, h = 16, text = "On/Off" } },
    -- Container.enchantItem: the button, on the server
    on_button = function(ctx, id)
        local t = sc.tiles.get(ctx.x, ctx.y, ctx.z, ctx.dimension)
        if t then t.data.running = t.data.running == false end
        return true
    end,
}

------------------------------------------------------------------------ the chunk loader
-- ForgeChunkManager: a ticket per loader, its chunk forced while the block stands; at world load the callback forces
-- them again from what each ticket saved
sc.blocks.register {
    name = "chunk_loader", display_name = "Chunk Loader", material = "iron", hardness = 5, texture = "chunk_loader",
    on_placed = function(ctx)
        if ctx.remote then return end
        local t = sc.chunks.request_ticket(ctx.dimension)
        if not t then sc.log("no ticket left for the chunk loader at " .. ctx.x .. " " .. ctx.y .. " " .. ctx.z) return end
        local d = t:mod_data()
        d.x, d.y, d.z = ctx.x, ctx.y, ctx.z
        t:force(math.floor(ctx.x / 16), math.floor(ctx.z / 16))
    end,
    on_removed = function(ctx)
        if ctx.remote then return end
        for _, t in ipairs(sc.chunks.tickets(ctx.dimension)) do
            local d = t:mod_data()
            if d.x == ctx.x and d.y == ctx.y and d.z == ctx.z then t:release() end
        end
    end,
}

sc.chunks.set_callback {
    -- OrderedLoadingCallback: keep the tickets whose loader is still there
    ordered = function(tickets, dim, max)
        local keep = {}
        for _, t in ipairs(tickets) do
            local d = t:mod_data()
            if d.x and sc.world.get_block(d.x, d.y, d.z, dim) == "copperflow:chunk_loader" then keep[#keep + 1] = t end
        end
        return keep
    end,
    loaded = function(tickets, dim)
        for _, t in ipairs(tickets) do
            local d = t:mod_data()
            t:force(math.floor(d.x / 16), math.floor(d.z / 16))
        end
    end,
}

------------------------------------------------------------------------ recipes
sc.recipes.shaped { result = "copperflow:smelter", pattern = { "III", "IFI", "IBI" },
                    key = { I = "minecraft:iron_ingot", F = "minecraft:furnace", B = "minecraft:bucket" } }
sc.recipes.shaped { result = "copperflow:chunk_loader", pattern = { "OEO", "EDE", "OEO" },
                    key = { O = "minecraft:obsidian", E = "minecraft:ender_pearl", D = "minecraft:diamond_block" } }
