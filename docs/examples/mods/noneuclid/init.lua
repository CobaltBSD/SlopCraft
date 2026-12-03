-- Non-Euclid: space that does not add up, from Lua - seamless portals (sc.portals) and gravity regions
-- (sc.regions), the engine's non-Euclidean API (docs/manual ch. 19 "Non-Euclidean space", ch. 11 "Portals").
--
-- A portal is a window from one place onto another: you see through it with the right perspective, walk or throw
-- things through it, and see yourself in it, with no loading screen and nothing on screen jumping as you cross. The
-- mod builds what that makes possible, each with one command (they build in front of you, to the east):
--
--   /neu room       a shed of 3 x 3 whose door opens into a hall of 15 x 15 - bigger on the inside
--   /neu corridor   a corridor that never ends: its far end is its near end, ten blocks on
--   /neu stairs     a staircase that climbs forever and never gets higher than its roof
--   /neu tunnel     a tunnel six blocks long outside and forty inside
--   /neu rooms      a hut with two doors and two different rooms in it, one for each door
--   /neu mirror     a mirror (a portal onto itself, reflected)
--   /neu gravity    a room of low gravity and one where it pulls upwards (the camera rolls over)
--   /neu nether     a doorway into the Nether and back: a frame here, a room there (no loading screen)
--   /neu demo       all of them at once, side by side
--   /neu wand       the Portal Wand: right-click a block to mark a doorway, again to mark another - in the same
--                   dimension or another one; a pair of portals joins the two (sneak and click to remove them)
--   /neu list, /neu info, /neu clear [kind]
--
-- What the engine does and the mod does not: the views through the portals (drawn from a second camera, clipped to
-- the doorway, recursively), the crossing (position, look and speed carried through the portal's transform, on the
-- client and on the server alike), the same for every entity, saving the portals with the world (in a file of
-- SlopCraft's own that vanilla never reads), and sending them to every SlopCraft client in the world. The mod only
-- builds rooms and says where the doorways are. The blocks are vanilla's; the wand's texture is this mod's own.

local TAG = "neu:"

-- ------------------------------------------------------------------ building

-- a block is "name" or {"name", {property = value}}
local function setb(x, y, z, block, dim)
    if type(block) == "table" then sc.world.set_state(x, y, z, block[1], block[2], dim)
    else sc.world.set_state(x, y, z, block, dim) end
end
local function fill(x1, y1, z1, x2, y2, z2, block, dim)
    for x = math.min(x1, x2), math.max(x1, x2) do
        for y = math.min(y1, y2), math.max(y1, y2) do
            for z = math.min(z1, z2), math.max(z1, z2) do setb(x, y, z, block, dim) end
        end
    end
end

-- a closed box of `wall` from (x1, y1, z1) to (x2, y2, z2), air inside
local function box(x1, y1, z1, x2, y2, z2, wall, dim)
    fill(x1, y1, z1, x2, y2, z2, wall, dim)
    fill(x1 + 1, y1 + 1, z1 + 1, x2 - 1, y2 - 1, z2 - 1, "minecraft:air", dim)
end

local function floor_y(ctx) return math.floor(ctx.y) - 1 end   -- the block the sender stands on

-- how deep the rooms that are not where they seem are put: underground, below what they belong to
local function below(gy, depth) return math.max(8, gy - depth) end

-- ------------------------------------------------------------------ the portals

-- a pair of portals: entrance frame a (seen from `a.facing`), exit frame b (walked out of towards `b.facing`)
-- (b.dimension: the exit's world, when it is another dimension's)
local function pair(kind, a, b, w, h, dim, extra)
    local def = {
        x = a.x, y = a.y, z = a.z, facing = a.facing,
        to = { x = b.x, y = b.y, z = b.z, facing = b.facing, dimension = b.dimension },
        width = w, height = h, pair = true, tag = TAG .. kind, dimension = dim,
    }
    for k, v in pairs(extra or {}) do def[k] = v end
    return sc.portals.add(def)
end

-- ------------------------------------------------------------------ the rooms

-- Bigger on the inside: a shed whose west door is a portal into a hall 30 blocks under it, and the hall's door
-- one back out of the shed's. The shed's own inside is never seen.
local function build_room(ox, gy, oz, dim)
    box(ox, gy, oz - 2, ox + 4, gy + 4, oz + 2, { "minecraft:planks", { variant = "spruce" } }, dim)
    fill(ox, gy + 4, oz - 2, ox + 4, gy + 4, oz + 2, { "minecraft:planks", { variant = "dark_oak" } }, dim)
    fill(ox, gy + 1, oz, ox, gy + 2, oz, "minecraft:air", dim)          -- the door, in the west wall
    local ry = below(gy, 30)
    box(ox, ry, oz - 8, ox + 16, ry + 8, oz + 8, "minecraft:stonebrick", dim)
    fill(ox + 1, ry, oz - 7, ox + 15, ry, oz + 7, "minecraft:quartz_block", dim)
    for i = 0, 3 do
        local x = ox + 3 + i * 4
        for _, z in ipairs({ oz - 4, oz, oz + 4 }) do setb(x, ry + 8, z, "minecraft:glowstone", dim) end
        setb(x, ry + 3, oz - 7, "minecraft:sea_lantern", dim)
        setb(x, ry + 3, oz + 7, "minecraft:sea_lantern", dim)
        fill(x, ry + 1, oz - 6, x, ry + 7, oz - 6, { "minecraft:quartz_block", { variant = "lines_y" } }, dim)   -- pillars
        fill(x, ry + 1, oz + 6, x, ry + 7, oz + 6, { "minecraft:quartz_block", { variant = "lines_y" } }, dim)
    end
    fill(ox + 6, ry, oz - 1, ox + 10, ry, oz + 1, { "minecraft:wool", { color = "blue" } }, dim)          -- a carpet of blue
    setb(ox + 8, ry + 1, oz, "minecraft:enchanting_table", dim)
    fill(ox, ry + 1, oz, ox, ry + 2, oz, "minecraft:air", dim)          -- the hall's door, in its west wall
    return pair("room", { x = ox, y = gy + 2, z = oz + 0.5, facing = "west" },
                        { x = ox + 1, y = ry + 2, z = oz + 0.5, facing = "east" }, 1, 2, dim)
end

-- The endless corridor: under a glass roof (the same light everywhere, so no seam shows), its east end at x + 12 is
-- a portal onto the corridor at x + 2, facing on: walking east you come back to where you were ten blocks ago, and
-- looking either way you see it go on (the portal is seen in itself, four times deep).
local function build_corridor(cx, gy, cz, dim)
    box(cx - 2, gy, cz - 2, cx + 16, gy + 4, cz + 2, "minecraft:stonebrick", dim)
    fill(cx - 1, gy + 4, cz - 1, cx + 15, gy + 4, cz + 1, "minecraft:glass", dim)
    fill(cx - 1, gy, cz - 1, cx + 15, gy, cz + 1, { "minecraft:planks", { variant = "dark_oak" } }, dim)
    for x = cx - 1, cx + 15 do if (x - cx) % 2 == 0 then setb(x, gy, cz, { "minecraft:planks", { variant = "birch" } }, dim) end end
    fill(cx + 7, gy + 1, cz - 2, cx + 7, gy + 2, cz - 2, "minecraft:air", dim)   -- the way in, half way along
    return pair("corridor", { x = cx + 12, y = gy + 2.5, z = cz + 0.5, facing = "west" },
                            { x = cx + 2, y = gy + 2.5, z = cz + 0.5, facing = "east" }, 3, 3, dim, { depth = 5 })
end

-- The endless staircase: eight steps up, a landing, and the landing at the top is the landing at the bottom.
local function build_stairs(sx, gy, sz, dim)
    box(sx - 4, gy - 1, sz - 2, sx + 13, gy + 14, sz + 2, { "minecraft:sandstone", { type = "smooth_sandstone" } }, dim)
    fill(sx - 3, gy, sz - 1, sx, gy, sz + 1, "minecraft:sandstone", dim)              -- the bottom landing
    for i = 1, 8 do
        local x = sx + i
        fill(x, gy, sz - 1, x, gy + i - 1, sz + 1, "minecraft:sandstone", dim)
        fill(x, gy + i, sz - 1, x, gy + i, sz + 1, { "minecraft:sandstone_stairs", { facing = "east" } }, dim)
        fill(x, gy + i + 5, sz - 1, x, gy + 13, sz + 1, { "minecraft:sandstone", { type = "smooth_sandstone" } }, dim)  -- the roof steps up too
    end
    fill(sx - 3, gy + 5, sz - 1, sx, gy + 13, sz + 1, { "minecraft:sandstone", { type = "smooth_sandstone" } }, dim)
    fill(sx + 9, gy, sz - 1, sx + 12, gy + 8, sz + 1, "minecraft:sandstone", dim)     -- the top landing
    for x = sx - 4, sx + 13 do
        local top = x <= sx and gy + 5 or x >= sx + 9 and gy + 13 or gy + (x - sx) + 5
        fill(x, top + 1, sz - 2, x, gy + 14, sz + 2, "minecraft:air", dim)            -- open to the sky above
        if x >= sx - 3 and x <= sx + 12 then
            fill(x, top, sz - 1, x, top, sz + 1, "minecraft:glass", dim)              -- under a glass roof
        end
    end
    fill(sx, gy + 1, sz - 2, sx, gy + 2, sz - 2, "minecraft:air", dim)                -- the way in
    return pair("stairs", { x = sx + 10, y = gy + 11, z = sz + 0.5, facing = "west" },
                          { x = sx, y = gy + 3, z = sz + 0.5, facing = "east" }, 3, 4, dim, { depth = 5 })
end

-- Six blocks outside, forty inside: each mouth of a short tunnel is a portal into a long one underground, whose far
-- end comes out of the other mouth.
local function build_tunnel(tx, gy, tz, dim)
    box(tx, gy, tz - 2, tx + 5, gy + 4, tz + 2, "minecraft:cobblestone", dim)
    fill(tx, gy + 1, tz - 1, tx + 5, gy + 3, tz + 1, "minecraft:air", dim)            -- open at both ends
    local ly = below(gy, 20)
    box(tx - 4, ly, tz - 2, tx + 44, ly + 4, tz + 2, "minecraft:cobblestone", dim)
    fill(tx - 3, ly, tz - 1, tx + 43, ly, tz + 1, "minecraft:gravel", dim)
    for x = tx, tx + 40, 5 do setb(x, ly + 4, tz, "minecraft:glowstone", dim) end
    fill(tx - 3, ly + 1, tz - 1, tx - 3, ly + 3, tz + 1, "minecraft:cobblestone", dim)
    local a1, b1 = pair("tunnel", { x = tx, y = gy + 2.5, z = tz + 0.5, facing = "west" },
                                  { x = tx, y = ly + 2.5, z = tz + 0.5, facing = "east" }, 3, 3, dim)
    local a2, b2 = pair("tunnel", { x = tx + 40, y = ly + 2.5, z = tz + 0.5, facing = "west" },
                                  { x = tx + 6, y = gy + 2.5, z = tz + 0.5, facing = "east" }, 3, 3, dim)
    return a1, b1, a2, b2
end

-- Direction-dependent: one hut, two doors, and what is inside depends on which you take - warm through the west
-- door, cold through the east one.
local function build_rooms(hx, gy, hz, dim)
    box(hx, gy, hz - 2, hx + 4, gy + 4, hz + 2, "minecraft:brick_block", dim)
    fill(hx, gy + 1, hz, hx, gy + 2, hz, "minecraft:air", dim)
    fill(hx + 4, gy + 1, hz, hx + 4, gy + 2, hz, "minecraft:air", dim)
    local ay, by = below(gy, 30), below(gy, 45)
    box(hx, ay, hz - 5, hx + 10, ay + 6, hz + 5, "minecraft:red_nether_brick", dim)
    fill(hx + 1, ay, hz - 4, hx + 9, ay, hz + 4, { "minecraft:wool", { color = "red" } }, dim)
    for _, z in ipairs({ hz - 3, hz + 3 }) do setb(hx + 5, ay + 6, z, "minecraft:glowstone", dim) end
    setb(hx + 8, ay + 1, hz, "minecraft:furnace", dim)
    fill(hx, ay + 1, hz, hx, ay + 2, hz, "minecraft:air", dim)
    box(hx - 6, by, hz - 5, hx + 4, by + 6, hz + 5, "minecraft:packed_ice", dim)
    fill(hx - 5, by, hz - 4, hx + 3, by, hz + 4, "minecraft:snow", dim)
    for _, z in ipairs({ hz - 3, hz + 3 }) do setb(hx - 1, by + 6, z, "minecraft:sea_lantern", dim) end
    fill(hx + 4, by + 1, hz, hx + 4, by + 2, hz, "minecraft:air", dim)
    local a = pair("rooms", { x = hx, y = gy + 2, z = hz + 0.5, facing = "west" },
                            { x = hx + 1, y = ay + 2, z = hz + 0.5, facing = "east" }, 1, 2, dim)
    local b = pair("rooms", { x = hx + 5, y = gy + 2, z = hz + 0.5, facing = "east" },
                            { x = hx + 4, y = by + 2, z = hz + 0.5, facing = "west" }, 1, 2, dim)
    return a, b
end

-- A mirror: a portal whose exit is its entrance, reflected. Nothing goes through it; it shows you yourself.
local function build_mirror(mx, gy, mz, dim)
    fill(mx + 1, gy + 1, mz - 2, mx + 1, gy + 5, mz + 2, "minecraft:quartz_block", dim)
    fill(mx + 2, gy + 1, mz - 2, mx + 2, gy + 5, mz + 2, "minecraft:stonebrick", dim)
    return sc.portals.add { x = mx + 1, y = gy + 3, z = mz + 0.5, facing = "west", width = 3, height = 3,
                            mirror = true, players = false, entities = false, depth = 2,
                            tint = { 0.6, 0.65, 0.7 }, tag = TAG .. "mirror", dimension = dim }
end

-- Gravity: a glass room where it is a sixth of the world's (jump), and one beside it where it pulls up (you fall
-- onto the ceiling, and the camera rolls over to stand you on it)
local function build_gravity(gx, gy, gz, dim)
    box(gx, gy, gz - 3, gx + 6, gy + 12, gz + 3, "minecraft:glass", dim)
    fill(gx, gy + 1, gz, gx, gy + 2, gz, "minecraft:air", dim)
    box(gx + 6, gy, gz - 3, gx + 12, gy + 6, gz + 3, { "minecraft:stained_glass", { color = "purple" } }, dim)
    fill(gx + 6, gy + 1, gz, gx + 6, gy + 2, gz, "minecraft:air", dim)
    local a = sc.regions.add { min = { gx + 1, gy + 1, gz - 2 }, max = { gx + 6, gy + 12, gz + 3 }, gravity = 1 / 6,
                               roll = 0, tag = TAG .. "gravity", dimension = dim }
    local b = sc.regions.add { min = { gx + 7, gy + 1, gz - 2 }, max = { gx + 12, gy + 6, gz + 3 }, gravity = -1,
                               tag = TAG .. "gravity", dimension = dim }
    return a, b
end

-- A doorway into the Nether: an obsidian frame standing here, and a room of nether bricks in the Nether at an
-- eighth of the distance, its doorway the frame's other side. Walking through changes dimension without a loading
-- screen. The view through the frame is the room as it was when you were last in it (a client holds one dimension:
-- the engine keeps a picture of the far side from each visit); before the first visit, the colour of the Nether's
-- air.
local function nether_lamps(nx, ny, nz, block)
    for _, z in ipairs({ nz - 2, nz + 2 }) do
        setb(nx + 3, ny + 6, z, block, -1)
        setb(nx + 6, ny + 6, z, block, -1)
    end
end

local function build_nether(ox, gy, oz, dim)
    fill(ox, gy + 1, oz - 1, ox, gy + 3, oz - 1, "minecraft:obsidian", dim)
    fill(ox, gy + 1, oz + 1, ox, gy + 3, oz + 1, "minecraft:obsidian", dim)
    setb(ox, gy + 3, oz, "minecraft:obsidian", dim)
    fill(ox, gy + 1, oz, ox, gy + 2, oz, "minecraft:air", dim)
    local nx, ny, nz = math.floor(ox / 8), 70, math.floor(oz / 8)
    box(nx, ny, nz - 4, nx + 8, ny + 6, nz + 4, "minecraft:nether_brick", -1)
    fill(nx + 1, ny + 1, nz - 3, nx + 7, ny + 5, nz + 3, "minecraft:air", -1)
    nether_lamps(nx, ny, nz, "minecraft:glowstone")
    fill(nx + 5, ny + 1, nz - 1, nx + 6, ny + 1, nz + 1, "minecraft:soul_sand", -1)
    fill(nx, ny + 1, nz, nx, ny + 2, nz, "minecraft:air", -1)
    return pair("nether", { x = ox + 0.5, y = gy + 2, z = oz + 0.5, facing = "west" },
                          { x = nx + 1, y = ny + 2, z = nz + 0.5, facing = "east", dimension = -1 }, 1, 2, dim)
end

local BUILD = {
    room = build_room, corridor = build_corridor, stairs = build_stairs, tunnel = build_tunnel,
    rooms = build_rooms, mirror = build_mirror, gravity = build_gravity, nether = build_nether,
}
-- /neu demo: where each goes, in blocks from the sender (east, south)
local DEMO = {
    { "room", 4, 0 }, { "corridor", 4, 22 }, { "stairs", 4, 36 }, { "tunnel", 4, 50 },
    { "rooms", 4, 64 }, { "mirror", 4, -12 }, { "gravity", 4, -24 }, { "nether", 4, -36 },
}

-- ------------------------------------------------------------------ the crossings

local crossed = {}
sc.on("portal_cross", function(e)
    -- the portal is in the world the entity came from: its own still, unless the portal led into another dimension
    local p = sc.portals.get(e.portal, e.portal_dimension)
    local kind = p and p.tag or "?"
    crossed[kind] = (crossed[kind] or 0) + 1
    if e.player then sc.log(("%s went through portal %d (%s)"):format(e.player, e.portal, kind)) end
    -- the Nether room's lamps, taken out and put in again a few seconds after somebody arrives: a light is spread
    -- only where the area around it is loaded (as in vanilla), and the room was built from another dimension with
    -- nobody near it
    if e.player and kind == TAG .. "nether" and p.to.dimension == -1 then
        local nx, ny, nz = p.to.x - 1, p.to.y - 2, p.to.z - 0.5
        sc.schedule(100, function() nether_lamps(nx, ny, nz, "minecraft:air") end)
        sc.schedule(105, function() nether_lamps(nx, ny, nz, "minecraft:glowstone") end)
    end
end)

-- ------------------------------------------------------------------ the wand

local marks = {}   -- player -> the first doorway they marked

-- the doorway a click marks: on top of the block, facing the player (the nearest of the four directions)
local function mark_of(e, yaw)
    local f = math.floor(((yaw % 360) + 45) / 90) % 4      -- 0 south, 1 west, 2 north, 3 east: where the player looks
    local facing = ({ "north", "east", "south", "west" })[f + 1]   -- the doorway faces back at them
    return { x = e.x + 0.5, y = e.y + 2, z = e.z + 0.5, facing = facing }
end

sc.items.register {
    name = "portal_wand",
    texture = "portal_wand",
    max_stack = 1,
    on_use_block = function(e)
        if e.remote or not e.player then return true end
        local pl = sc.players.get(e.player)
        if e.sneaking then
            -- the wand's portals in every world they can be in (a pair across dimensions has a half in each;
            -- a dimension the server does not have is an error, which pcall takes)
            local n = 0
            for _, d in ipairs({ -1, 0, 1 }) do
                local ok, k = pcall(sc.portals.clear, d, TAG .. "wand")
                if ok then n = n + k end
            end
            marks[e.player] = nil
            sc.players.message(e.player, ("removed %d portal(s)"):format(n))
            return true
        end
        local m = mark_of(e, pl.yaw or 0)
        local first = marks[e.player]
        m.dimension = e.dimension
        if not first then
            marks[e.player] = m
            sc.players.message(e.player, ("first doorway at %d %d %d, facing %s"):format(e.x, e.y + 1, e.z, m.facing))
        else
            marks[e.player] = nil
            -- walking into the first you come out of the second towards where you stood to mark it - in this
            -- dimension or another: mark one doorway, go through a Nether portal, mark the other
            local a, b = pair("wand", first, m, 1, 2, first.dimension)
            sc.players.message(e.player, ("portals %d and %d join the two doorways%s"):format(a, b,
                first.dimension ~= e.dimension and (" (dimensions %d and %d)"):format(first.dimension, e.dimension) or ""))
        end
        return true
    end,
}

-- ------------------------------------------------------------------ /neu

local function describe(p)
    return ("%d %s at %.1f %.1f %.1f -> %.1f %.1f %.1f%s%s"):format(p.id, p.tag, p.x, p.y, p.z, p.to.x, p.to.y, p.to.z,
        p.mirror and " (mirror)" or "", p.to.dimension ~= p.dimension and (" in dimension %d"):format(p.to.dimension) or "")
end

sc.commands.register {
    name = "neu",
    usage = "/neu <room|corridor|stairs|tunnel|rooms|mirror|gravity|nether|demo|wand|list|info|clear [kind]>",
    permission = 2,
    complete = function(ctx)
        return { "room", "corridor", "stairs", "tunnel", "rooms", "mirror", "gravity", "nether", "demo", "wand", "list", "info", "clear" }
    end,
    run = function(ctx)
        local what = ctx.args[1]
        local dim = nil   -- everything below in the world the command is given in
        if (BUILD[what] or what == "demo") and not ctx.x then return "a place is needed: run it as a player" end
        local x, gy, z = math.floor(ctx.x or 0), ctx.x and floor_y(ctx) or 0, math.floor(ctx.z or 0)
        if BUILD[what] then
            BUILD[what](x + 4, gy, z, dim)
            return ("built the %s"):format(what)
        elseif what == "demo" then
            for _, d in ipairs(DEMO) do BUILD[d[1]](x + d[2], gy, z + d[3], dim) end
            return "built every one of them"
        elseif what == "wand" and ctx.player then
            sc.players.give(ctx.player, "noneuclid:portal_wand", 1)
            return "a Portal Wand"
        elseif what == "list" then
            local out = {}
            for _, p in ipairs(sc.portals.list(dim)) do out[#out + 1] = describe(p) end
            for _, g in ipairs(sc.regions.list(dim)) do
                out[#out + 1] = ("region %d %s gravity %.2f"):format(g.id, g.tag, g.gravity)
            end
            return #out > 0 and table.concat(out, "\n") or "no portals here"
        elseif what == "info" then
            local out = {}
            for k, n in pairs(crossed) do out[#out + 1] = ("%s: %d crossing(s)"):format(k, n) end
            table.sort(out)
            return #out > 0 and table.concat(out, ", ") or "nothing has gone through a portal yet"
        elseif what == "clear" then
            -- this mod's own (all of them, or one kind's): what other mods made stays
            local prefix, n = TAG .. (ctx.args[2] or ""), 0
            for _, p in ipairs(sc.portals.list(dim)) do
                if p.tag:sub(1, #prefix) == prefix then
                    -- a pair into another dimension has its other half there: link is its id in that world
                    if p.link and p.to.dimension ~= p.dimension and sc.portals.remove(p.link, p.to.dimension) then
                        n = n + 1
                    end
                    sc.portals.remove(p.id, dim)
                    n = n + 1
                end
            end
            for _, g in ipairs(sc.regions.list(dim)) do
                if g.tag:sub(1, #prefix) == prefix then sc.regions.remove(g.id, dim); n = n + 1 end
            end
            return ("removed %d portal(s) and region(s)"):format(n)
        end
        return false
    end,
}
