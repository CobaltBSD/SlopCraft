-- tests/luastruct/lstruct: the mod tests/test_luastruct.c loads. Its structure, its replacements of vanilla's cave
-- and ravine carvers and village generator, all in dimension 7 only (the test opens the overworld's generator there);
-- the C side generates the chunks and checks the blocks, and /lstruct <what> answers with what the mod saw.

local built = {}        -- every box a piece was built in (StructureStart.generateStructure's chunk box)
local chests = {}       -- where the base's chest went
local slabs = {}        -- where its slab and its wool went
local carved = 0

-- StructureComponent.buildComponent's way of growing a start: a wing beside the base, unless it would meet a piece
local function wing(start, base, random)
    local b = base.box
    local box = { b[4] + 1, b[2], b[3] + 4, b[4] + 7, b[2] + 3, b[3] + 10 }
    if not start:intersecting(box) then
        return start:add { type = "wing", box = box, facing = base.facing, depth = base.depth + 1, data = { n = random:int(100) } }
    end
end

local TOWER = sc.structures.register {
    name = "LsTower", dimensions = { 7 }, spacing = { 8, 3, 1234567 },
    start = function(start, ctx)
        assert(ctx.dimension == 7 and ctx.structure == "LsTower" and ctx.random)
        local f = sc.structures.random_facing(ctx.random)
        local x, z = ctx.x * 16 + 2, ctx.z * 16 + 2
        local base = start:add { type = "base", facing = f,
                                 box = sc.structures.component_box(x, 70, z, 0, 0, 0, 21, 6, 21, f),
                                 data = { floors = 1 + ctx.random:int(3), name = "tower" } }
        assert(wing(start, base, ctx.random))
        start.data.seen = ctx.x .. "," .. ctx.z
    end,
    pieces = {
        base = function(piece, view)
            built[#built + 1] = view.box
            view:fill(0, 0, 0, 20, 5, 20, "minecraft:purpur_block", "minecraft:air")
            if view:inside(3, 1, 3) then
                assert(view:chest(3, 1, 3, "minecraft:chests/simple_dungeon"))
                local x, y, z = view:to_world(3, 1, 3)
                chests[#chests + 1] = x .. " " .. y .. " " .. z
            end
            if view:inside(1, 1, 1) and view:inside(2, 1, 1) then
                view:set(1, 1, 1, { "minecraft:stone_slab", { half = "top" } })
                view:set(2, 1, 1, "minecraft:wool@14")
                local x, y, z = view:to_world(1, 1, 1)
                local x2, y2, z2 = view:to_world(2, 1, 1)
                slabs[#slabs + 1] = x .. " " .. y .. " " .. z .. " " .. x2 .. " " .. y2 .. " " .. z2
            end
            -- outside the box being generated: nothing happens
            view:set(-40, 0, -40, "minecraft:purpur_block")
        end,
        wing = { build = function(piece, view)
            built[#built + 1] = view.box
            view:fill(0, 0, 0, 6, 3, 6, "minecraft:purpur_block", "minecraft:air")
        end },
    },
}
assert(TOWER == "LsTower")
-- two more IWorldGenerators, registered heavier first: GameRegistry.generateWorld runs the lighter first, at the end of
-- the chunk's own populate (Chunk.populate), before any neighbour is populated; "order" lists each chunk they ran for
-- since it was last asked
local order = {}
local function marker(name, weight)
    sc.structures.register { name = name, dimensions = { 7 }, weight = weight, range = 0,
        can_spawn = function(ctx)
            order[#order + 1] = name .. "@" .. ctx.x .. "," .. ctx.z
            return false
        end,
        start = function() end }
end
marker("LsHeavy", 5)
marker("LsLight", -3)
-- vanilla's names and a name taken twice are refused
assert(not pcall(sc.structures.register, { name = "Village", spacing = { 8, 3, 1 }, start = function() end }))
assert(not pcall(sc.structures.register, { name = "LsTower", spacing = { 8, 3, 1 }, start = function() end }))
assert(not pcall(sc.structures.register, { name = "bad name", spacing = { 8, 3, 1 }, start = function() end }))
assert(not pcall(sc.structures.replace, "volcano", {}))
-- the boxes
local cb = sc.structures.component_box(0, 64, 0, 0, 0, 0, 5, 3, 7, "north")
assert(cb[1] == 0 and cb[3] == -6 and cb[4] == 4 and cb[6] == 0 and cb[5] == 66)
assert(sc.structures.intersects({ 0, 0, 0, 5, 5, 5 }, { 5, 5, 5, 9, 9, 9 }) and not sc.structures.inside({ 0, 0, 0, 1, 1, 1 }, 2, 0, 0))

-- InitMapGenEvent: the caves as vanilla's plus a mark in every chunk, no ravines, and villages of the mod's own
sc.structures.replace("cave", { dimensions = { 7 }, generate = function(chunk, ctx)
    assert(ctx.dimension == 7 and ctx.random)
    chunk:vanilla()
    chunk:set(7, 1, 7, "minecraft:glass")
    carved = carved + 1
end })
sc.structures.replace("ravine", { dimensions = { 7 } })
sc.structures.replace("village", {
    dimensions = { 7 }, spacing = { 6, 2, 777 },
    start = function(start, ctx)
        local x, z = ctx.x * 16 + 4, ctx.z * 16 + 4
        start:add { type = "pillar", box = { x, 60, z, x + 2, 90, z + 2 } }
    end,
    build = function(piece, view)   -- no facing: the world's coordinates
        local b = piece.box
        view:fill(b[1], b[2], b[3], b[4], b[5], b[6], "minecraft:gold_block")
    end,
})

local function box_text(b) return table.concat(b, " ") end
local function data_text(d)
    local keys = {}
    for k in pairs(d or {}) do keys[#keys + 1] = k end
    table.sort(keys)
    local out = {}
    for _, k in ipairs(keys) do out[#out + 1] = k .. "=" .. tostring(d[k]) end
    return table.concat(out, ",")
end
local function pieces_of(name)
    local out = {}
    for _, s in ipairs(sc.structures.starts(name, 7)) do
        for _, p in ipairs(s.pieces) do out[#out + 1] = box_text(p.box) end
    end
    return table.concat(out, ";")
end

sc.commands.register {
    name = "lstruct", permission = 0,
    run = function(ctx)
        local what = ctx.args[1]
        if what == "dump" then
            local out = {}
            for _, s in ipairs(sc.structures.starts("LsTower", 7)) do
                local ps = {}
                for _, p in ipairs(s.pieces) do
                    ps[#ps + 1] = p.type .. "(" .. box_text(p.box) .. "/" .. tostring(p.facing) .. "/" .. p.depth .. "/" .. data_text(p.data) .. ")"
                end
                out[#out + 1] = s.x .. "," .. s.z .. ":" .. s.id .. ":" .. box_text(s.box) .. ":" .. data_text(s.data) .. ":" .. table.concat(ps, "")
            end
            table.sort(out)   -- the starts themselves; their order is the map's (keys)
            return table.concat(out, "\n")
        elseif what == "keys" then
            -- structureMap.values()' order: fastutil's Long2ObjectOpenHashMap, as for vanilla's structures
            local out = {}
            for _, s in ipairs(sc.structures.starts("LsTower", 7)) do out[#out + 1] = s.x .. "," .. s.z end
            return table.concat(out, ";")
        elseif what == "count" then
            return tostring(#sc.structures.starts("LsTower", 7))
        elseif what == "pieces" then
            return pieces_of("LsTower")
        elseif what == "villages" then
            return pieces_of("Village")
        elseif what == "built" then
            local out = {}
            for _, b in ipairs(built) do out[#out + 1] = b[1] .. " " .. b[3] end
            return table.concat(out, ";")
        elseif what == "chests" then
            return table.concat(chests, ";")
        elseif what == "slabs" then
            return table.concat(slabs, ";")
        elseif what == "order" then   -- what ran since the last time asked
            local r = table.concat(order, ";")
            order = {}
            return r
        elseif what == "carved" then
            return tostring(carved)
        elseif what == "inside" then
            local x, y, z = tonumber(ctx.args[2]), tonumber(ctx.args[3]), tonumber(ctx.args[4])
            return tostring(sc.structures.is_inside("LsTower", x, y, z, 7)) .. " " .. tostring(sc.structures.in_bounds("LsTower", x, y, z, 7))
        elseif what == "nearest" then
            local x, z = sc.structures.nearest(ctx.args[2], tonumber(ctx.args[3]), tonumber(ctx.args[4]), 7)
            return tostring(x) .. " " .. tostring(z)
        end
        return false
    end,
}
