-- Copperworks: what a Forge mod's blocks, machines, items and mobs have beyond Coppercraft's - a block of its own
-- shape whose state follows its neighbours, a machine with an inventory that hoppers, comparators and a screen reach,
-- an item that carries data of its own, and a mob with its own model and its own AI.

sc.creative.tab { name = "copperworks", display_name = "Copperworks", icon = "copperworks:copper_pipe" }

-- ---------------------------------------------------------------- a pipe: its shape follows its connections
--
-- Six connections, none of them stored: the chunk keeps one state of the pipe, and getActualState (actual_state)
-- works the connections out from the neighbours wherever the game asks - its outline, what an entity bumps into and
-- the model drawn. Its boxes are a function of the state, worked out once per state when the block registers.

local SIDES = { "down", "up", "north", "south", "west", "east" }
local OFFSET = { down = { 0, -1, 0 }, up = { 0, 1, 0 }, north = { 0, 0, -1 }, south = { 0, 0, 1 },
                 west = { -1, 0, 0 }, east = { 1, 0, 0 } }
local LO, HI = 5 / 16, 11 / 16
local ARM = {   -- each connection's box, from the core to the face
    down = { LO, 0, LO, HI, LO, HI }, up = { LO, HI, LO, HI, 1, HI },
    north = { LO, LO, 0, HI, HI, LO }, south = { LO, LO, HI, HI, HI, 1 },
    west = { 0, LO, LO, LO, HI, HI }, east = { HI, LO, LO, 1, HI, HI },
}

local function connects(name)
    return name == "copperworks:copper_pipe" or name == "copperworks:copper_crate" or name == "minecraft:hopper"
end

local pipe_props = {}
for _, s in ipairs(SIDES) do pipe_props[s] = "bool" end

sc.blocks.register {
    name         = "copper_pipe",
    display_name = "Copper Pipe",
    texture      = "copper_pipe",
    hardness     = 1.0,
    sound        = "metal",
    material     = "iron",
    opaque       = false,
    properties   = pipe_props,
    actual       = SIDES,                     -- none of them is in the metadata
    actual_state = function(ctx)
        local s = {}
        for _, side in ipairs(SIDES) do
            local o = OFFSET[side]
            s[side] = connects(sc.world.get_block(ctx.x + o[1], ctx.y + o[2], ctx.z + o[3]))
        end
        return s
    end,
    -- getBoundingBox: the core grown to every connection (the outline); addCollisionBoxToList: the core and each arm
    bounding_box = function(state)
        local b = { LO, LO, LO, HI, HI, HI }
        for _, side in ipairs(SIDES) do
            if state[side] == "true" then
                local a = ARM[side]
                for i = 1, 3 do b[i] = math.min(b[i], a[i]) end
                for i = 4, 6 do b[i] = math.max(b[i], a[i]) end
            end
        end
        return b
    end,
    collision_boxes = function(state)
        local l = { { LO, LO, LO, HI, HI, HI } }
        for _, side in ipairs(SIDES) do if state[side] == "true" then l[#l + 1] = ARM[side] end end
        return l
    end,
    face_shape = "center_small",              -- a torch stands on it as on a fence post's top
}

-- its model: the core and an arm per connection, built in code for every state (ModelBakeEvent)
local TEX = "blocks/copperworks/copper_pipe"
sc.models.block("copper_pipe", function(state)
    local quads = sc.models.cube { from = { 5, 5, 5 }, to = { 11, 11, 11 }, texture = TEX }
    for _, side in ipairs(SIDES) do
        if state[side] == "true" then
            local a = ARM[side]
            local arm = sc.models.cube { from = { a[1] * 16, a[2] * 16, a[3] * 16 }, to = { a[4] * 16, a[5] * 16, a[6] * 16 },
                                         texture = TEX }
            for _, q in ipairs(arm) do quads[#quads + 1] = q end
        end
    end
    return quads
end, { textures = { TEX } })

-- ---------------------------------------------------------------- a crate: an inventory per position
--
-- The tile entity's 27 slots are the engine's own (TileEntityChest's shape): a hopper above fills the top two rows,
-- one below empties the bottom row (ISidedInventory), a comparator reads how full it is, the screen is a window of the
-- server's for whoever opens it, and breaking it drops what is inside.

sc.gui.register { name = "crate", title = "Copper Crate", rows = 3,
                  on_click = function(ctx) sc.log(("%s rearranged the crate at %d %d %d"):format(ctx.player or "?", ctx.x or 0, ctx.y or 0, ctx.z or 0)) end }

local TOP, BOTTOM = {}, {}
for i = 0, 17 do TOP[#TOP + 1] = i end
for i = 18, 26 do BOTTOM[#BOTTOM + 1] = i end

sc.blocks.register {
    name         = "copper_crate",
    display_name = "Copper Crate",
    texture      = "copper_crate",
    hardness     = 2.5,
    sound        = "wood",
    material     = "wood",
    comparator   = "inventory",               -- Container.calcRedstone of its tile entity
    on_activate  = function(ctx)
        if not ctx.remote then sc.gui.open("crate", ctx.player, ctx.x, ctx.y, ctx.z) end
        return true
    end,
}

sc.tiles.register {
    id     = "crate",
    blocks = { "copperworks:copper_crate" },
    inventory = {
        size        = 27,
        sides       = { down = BOTTOM, default = TOP },
        can_extract = function(tile, slot, stack, side) return slot >= 18 end,
        on_change   = function(tile) tile.data.changes = (tile.data.changes or 0) + 1 end,
        screen      = "crate",
    },
    on_load = function(tile) tile.data.changes = tile.data.changes or 0 end,
}

-- ---------------------------------------------------------------- a battery: data on the stack itself
--
-- An item stack capability (AttachCapabilitiesEvent<ItemStack>): kept in the stack's ForgeCaps, so it moves with the
-- stack, is saved with it and keeps two batteries of different charge from stacking. sync sends it to the client,
-- where the tooltip reads it (Forge's getNBTShareTag).

sc.capabilities.register { name = "charge", items = { "copper_battery" }, default = { stored = 0 }, sync = true }

sc.items.register {
    name         = "copper_battery",
    display_name = "Copper Battery",
    texture      = "copper_battery",
    max_stack    = 1,
    on_use       = function(e)
        if not e.remote then
            local c = sc.capabilities.get("copperworks:charge", "stack", e.stack)
            c.stored = math.min(c.stored + 10, 100)
            sc.players.message(e.player, ("Battery charged to %d"):format(c.stored))
        end
        return true
    end,
}

sc.on("item_tooltip", function(e)
    if e.stack.item ~= "copperworks:copper_battery" then return end
    local c = e.stack.caps and e.stack.caps["copperworks:charge"]
    e.lines[#e.lines + 1] = ("Charge: %d / 100"):format(c and c.stored or 0)
end)

-- ---------------------------------------------------------------- a crab: its own model, its own AI

local function near_battery(m)
    for _, name in ipairs(sc.players.list()) do
        local p = sc.players.get(name)
        if p and p.held == "copperworks:copper_battery" and (p.x - m.x) ^ 2 + (p.z - m.z) ^ 2 < 100 then return name end
    end
end

-- the task of its own: walk to a player holding a battery (EntityAITempt's shape, written out)
local FOLLOW_BATTERY = {
    mutex = 3,                                  -- moving and looking: what wander and watch_closest want too
    should_execute = function(m, self) self.player = near_battery(m); return self.player ~= nil end,
    should_continue = function(m, self)
        local p = self.player and sc.players.get(self.player)
        return p ~= nil and p.held == "copperworks:copper_battery"
    end,
    update = function(m, self)
        local p = sc.players.get(self.player)
        if not p then return end
        sc.ai.look_at(m.id, p.x, p.y + 1.62, p.z)
        if (p.x - m.x) ^ 2 + (p.z - m.z) ^ 2 > 4 then sc.ai.move_to(m.id, p.x, p.y, p.z, 1.2) else sc.ai.stop(m.id) end
    end,
    reset = function(m, self) sc.ai.stop(m.id); self.player = nil end,
}

local function leg(name, x, z, side, phase)
    return { name = name, parent = "body", pivot = { x, 1, z }, rotation = { 0, 0, side * 0.6 },
             boxes = { { side > 0 and 0 or -7, -1, -1, 7, 2, 2, uv = { 0, 20 } } }, phase = phase }
end

local CRAB_LEGS = { leg("leg_l1", 4, -2, 1, 0), leg("leg_l2", 4, 1, 1, math.pi), leg("leg_l3", 4, 4, 1, 0),
                    leg("leg_r1", -4, -2, -1, math.pi), leg("leg_r2", -4, 1, -1, 0), leg("leg_r3", -4, 4, -1, math.pi) }

local crab_parts = {
    { name = "body", pivot = { 0, 19, 0 }, boxes = { { -5, -2, -4, 10, 4, 9, uv = { 0, 0 } } } },
    { name = "eyes", parent = "body", pivot = { 0, -2, -3 }, boxes = { { -3, -3, -1, 1, 3, 1, uv = { 40, 0 } },
                                                                      { 2, -3, -1, 1, 3, 1, uv = { 40, 0 } } } },
    { name = "claw_l", parent = "body", pivot = { 4, 0, -4 }, boxes = { { -1, -1, -5, 3, 3, 5, uv = { 0, 14 } } } },
    { name = "claw_r", parent = "body", pivot = { -4, 0, -4 }, boxes = { { -2, -1, -5, 3, 3, 5, uv = { 16, 14 } } } },
}
for _, l in ipairs(CRAB_LEGS) do crab_parts[#crab_parts + 1] = l end

sc.entities.register {
    name          = "copper_crab",
    display_name  = "Copper Crab",
    base          = "pig",
    category      = "creature",
    width = 0.9, height = 0.6,
    health = 12, speed = 0.3,
    egg_primary = 0xB87333, egg_secondary = 0x5A2E12,
    texture = "copper_crab",
    -- ModelBase built in code: ModelRenderers with boxes, pivots (rotation points) and children
    model = {
        texture_size = { 64, 32 },
        shadow = 0.6,
        parts = crab_parts,
        -- setRotationAngles, once a frame for each crab drawn: legs scuttle with the limb swing, claws click
        animate = function(pose, crab, a)
            for _, l in ipairs(CRAB_LEGS) do
                local p = pose[l.name]
                p.ry = math.cos(a.limb_swing * 1.3 + l.phase) * 0.6 * a.limb_amount
                p.rz = p.rz + math.sin(a.limb_swing * 1.3 + l.phase) * 0.3 * a.limb_amount
            end
            pose.claw_l.rx = math.sin(a.age * 0.15) * 0.25
            pose.claw_r.rx = -math.sin(a.age * 0.15) * 0.25
            pose.body.ry = math.rad(a.head_yaw) * 0.3
        end,
    },
    -- initEntityAI: none of the pig's, five of vanilla's and one of its own
    ai = function(crab)
        sc.ai.clear(crab.id, "all")
        sc.ai.add(crab.id, 0, "swimming")
        sc.ai.add(crab.id, 1, "panic", { speed = 1.4 })
        sc.ai.add(crab.id, 3, FOLLOW_BATTERY)
        sc.ai.add(crab.id, 5, "wander", { speed = 0.8 })
        sc.ai.add(crab.id, 6, "watch_closest", { type = "minecraft:player", distance = 6 })
        sc.ai.add(crab.id, 7, "look_idle")
    end,
}

-- ---------------------------------------------------------------- what is going on, from the command line

sc.commands.register {
    name = "copperworks", usage = "/copperworks <ai|crate [x y z]|battery|items>", permission = 0,
    run = function(ctx)
        local what = ctx.args[1]
        if what == "ai" then
            for _, e in ipairs(sc.entities.near(ctx.x, ctx.y, ctx.z, 16, "copperworks:copper_crab")) do
                local names = {}
                for _, t in ipairs(sc.ai.tasks(e.id)) do
                    names[#names + 1] = ("%d:%s%s"):format(t.priority, t.name, t.running and "*" or "")
                end
                return ("crab %d: %s"):format(e.id, table.concat(names, " "))
            end
            return "no crab within 16 blocks"
        elseif what == "items" then
            local n = 0
            for _, e in ipairs(sc.entities.near(ctx.x, ctx.y, ctx.z, 16, "minecraft:item")) do n = n + (e.count or 0) end
            return ("%d dropped items within 16 blocks"):format(n)
        elseif what == "crate" then
            local cx, cy, cz = tonumber(ctx.args[2]), tonumber(ctx.args[3]), tonumber(ctx.args[4])
            for dx = -4, 4 do for dy = -2, 2 do for dz = -4, 4 do
                local t = cx and sc.tiles.get(cx, cy, cz)
                          or sc.tiles.get(math.floor(ctx.x) + dx, math.floor(ctx.y) + dy, math.floor(ctx.z) + dz)
                if t and t.id == "copperworks:crate" then
                    local n = 0
                    for _, s in pairs(t:items()) do n = n + s.count end
                    return ("crate at %d %d %d: %d items, comparator %d, %d changes"):format(t.x, t.y, t.z, n,
                        t:comparator(), t.data.changes or 0)
                end
            end end end
            return "no crate within 4 blocks"
        elseif what == "battery" and ctx.player then
            local c = sc.capabilities.get("copperworks:charge", "stack", sc.items.held(ctx.player))
            return c and ("held battery: %d"):format(c.stored) or "not holding a battery"
        end
        return false
    end,
}
