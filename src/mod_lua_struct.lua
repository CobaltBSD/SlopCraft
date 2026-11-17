-- mod_lua_struct.lua - the Lua half of mod_lua_struct.c: Forge's MapGenStructure family as sc.structures, a mod's own
-- structure (register) and InitMapGenEvent's replacement of one of vanilla's map generators (replace). Run after
-- mod_lua_sys.lua with its G; adds the glue's struct_* functions, which mod_lua_struct.c calls under the bus lock.
--
-- A structure's state per dimension is MapGenStructure's: the structure map (starts by chunk, the chunks that hold
-- none remembered so canSpawnStructureAtCoords is asked once), MapGenBase's Random, and the MapGenStructureData it is
-- saved as. A start is StructureStart: {x, z (its chunk), id, box, pieces, data}; a piece is StructureComponent:
-- {type, box, facing, depth, data}. Boxes are StructureBoundingBox's int array, {x0, y0, z0, x1, y1, z1}.
local G = ...
local S, sc, on, call, need_loading, sorted_keys, cur_dim = G._S, G._sc, G._on, G._call, G._need_loading,
    G._sorted_keys, G._cur_dim
local floor, min, max = math.floor, math.min, math.max

-- vanilla's getStructureName()s, which a mod's own structure may not take
local VANILLA = {Stronghold = true, Mansion = true, Monument = true, Village = true, Mineshaft = true, Temple = true,
                 Fortress = true, EndCity = true}
-- InitMapGenEvent.EventType by ordinal (gen_biome.h EVM_*); a structure's vanilla name and the dimension whose
-- generator vanilla gives it (its data/<Name>.dat; another dimension's is data/<Name>_DIM<n>.dat)
local TYPES = {
    cave = {id = 0, carver = true}, mineshaft = {id = 1, name = "Mineshaft", home = 0},
    nether_bridge = {id = 2, name = "Fortress", home = -1}, nether_cave = {id = 3, carver = true},
    ravine = {id = 4, carver = true}, scattered_feature = {id = 5, name = "Temple", home = 0},
    stronghold = {id = 6, name = "Stronghold", home = 0}, village = {id = 7, name = "Village", home = 0},
    ocean_monument = {id = 8, name = "Monument", home = 0}, woodland_mansion = {id = 9, name = "Mansion", home = 0},
    end_city = {id = 10, name = "EndCity", home = 1},
}
local HFACING = {north = true, south = true, west = true, east = true}
local PLANE = {"north", "east", "south", "west"}   -- EnumFacing.Plane.HORIZONTAL

local named = {}        -- getStructureName -> def (own structures and replaced ones)
local own = {}          -- the own structures by weight, then in the order registered (GameRegistry's generator order)
local replacing = {}    -- EVM type -> the replacement (a carver's or a structure's def)
local states = {}       -- def -> dimension -> its MapGenStructure state

local function key_of(x, z) return x * 67108864 + z end   -- ChunkPos.asLong, as a Lua number

------------------------------------------------------------------------------------------------------------------------
-- boxes: StructureBoundingBox
------------------------------------------------------------------------------------------------------------------------
local function box_of(b, what)
    if type(b) ~= "table" then error(what .. ": a box is {x0, y0, z0, x1, y1, z1}", 3) end
    for i = 1, 6 do
        if type(b[i]) ~= "number" then error(what .. ": a box is {x0, y0, z0, x1, y1, z1}", 3) end
    end
    return {floor(min(b[1], b[4])), floor(min(b[2], b[5])), floor(min(b[3], b[6])),
            floor(max(b[1], b[4])), floor(max(b[2], b[5])), floor(max(b[3], b[6]))}
end
local function intersects(a, b)
    return a[4] >= b[1] and a[1] <= b[4] and a[6] >= b[3] and a[3] <= b[6] and a[5] >= b[2] and a[2] <= b[5]
end
local function inside(b, x, y, z)
    return x >= b[1] and x <= b[4] and z >= b[3] and z <= b[6] and y >= b[2] and y <= b[5]
end

sc.structures = {}
-- new StructureBoundingBox(x0, y0, z0, x1, y1, z1), the corners in any order
function sc.structures.box(x0, y0, z0, x1, y1, z1) return box_of({x0, y0, z0, x1, y1, z1}, "sc.structures.box") end
-- StructureBoundingBox.getComponentToAddBoundingBox: a piece of size sx, sy, sz at x, y, z, offset by ox, oy, oz in
-- the piece's own axes, facing as given
function sc.structures.component_box(x, y, z, ox, oy, oz, sx, sy, sz, facing)
    if facing == "north" then return {x + ox, y + oy, z - sz + 1 + oz, x + sx - 1 + ox, y + sy - 1 + oy, z + oz}
    elseif facing == "south" then return {x + ox, y + oy, z + oz, x + sx - 1 + ox, y + sy - 1 + oy, z + sz - 1 + oz}
    elseif facing == "west" then return {x - sz + 1 + oz, y + oy, z + ox, x + oz, y + sy - 1 + oy, z + sx - 1 + ox}
    elseif facing == "east" then return {x + oz, y + oy, z + ox, x + sz - 1 + oz, y + sy - 1 + oy, z + sx - 1 + ox}
    end
    return {x + ox, y + oy, z + oz, x + sx - 1 + ox, y + sy - 1 + oy, z + sz - 1 + oz}
end
sc.structures.intersects = intersects
sc.structures.inside = inside
-- EnumFacing.Plane.HORIZONTAL.random(random)
function sc.structures.random_facing(random) return PLANE[random:int(4) + 1] end

------------------------------------------------------------------------------------------------------------------------
-- starts: StructureStart
------------------------------------------------------------------------------------------------------------------------
local Start = {}
Start.__index = Start

-- components.add: a piece {type, box, facing = "north" | "south" | "west" | "east" | nil, depth = 0, data = {}}
function Start:add(p)
    if type(p) ~= "table" or type(p.type) ~= "string" then error("start:add{type, box [, facing, depth, data]}", 2) end
    p.box = box_of(p.box, "start:add")
    if p.facing ~= nil and not HFACING[p.facing] then error("a piece faces north, south, west or east (or nothing)", 2) end
    p.depth = floor(p.depth or 0)
    if p.data == nil then p.data = {} end
    self.pieces[#self.pieces + 1] = p
    return p
end
-- StructureComponent.findIntersecting: the first piece whose box meets box
function Start:intersecting(box)
    for _, p in ipairs(self.pieces) do if intersects(p.box, box) then return p end end
end
-- updateBoundingBox: every piece's box, or getNewBoundingBox's empty one
function Start:update_box()
    local b
    for _, p in ipairs(self.pieces) do
        local q = p.box
        if not b then b = {q[1], q[2], q[3], q[4], q[5], q[6]}
        else
            b[1], b[2], b[3] = min(b[1], q[1]), min(b[2], q[2]), min(b[3], q[3])
            b[4], b[5], b[6] = max(b[4], q[4]), max(b[5], q[5]), max(b[6], q[6])
        end
    end
    self.box = b or {2147483647, 2147483647, 2147483647, -2147483648, -2147483648, -2147483648}
    return self.box
end
-- the start's box and every piece's moved
function Start:offset(dx, dy, dz)
    if not self.box then self:update_box() end
    local function move(b) b[1], b[2], b[3], b[4], b[5], b[6] = b[1] + dx, b[2] + dy, b[3] + dz, b[4] + dx, b[5] + dy, b[6] + dz end
    move(self.box)
    for _, p in ipairs(self.pieces) do move(p.box) end
end
-- markAvailableHeight(world, rand, offset): below sea level - offset, at a random depth when there is room
function Start:mark_available_height(random, offset)
    random = random or self.random
    local b = self.box or self:update_box()
    local n2 = S.sea_level(self.dimension) - (offset or 10)
    local n3 = b[5] - b[2] + 1 + 1
    if n3 < n2 then n3 = n3 + random:int(n2 - n3) end
    self:offset(0, n3 - b[5], 0)
end
-- setRandomHeight(world, rand, min, max)
function Start:set_random_height(random, lo, hi)
    random = random or self.random
    local b = self.box or self:update_box()
    local n3 = hi - lo + 1 - (b[5] - b[2] + 1)
    local n4 = n3 > 1 and lo + random:int(n3) or lo
    self:offset(0, n4 - b[2], 0)
end

------------------------------------------------------------------------------------------------------------------------
-- what canSpawnStructureAtCoords, getStructureStart and getNearestStructurePos are handed
------------------------------------------------------------------------------------------------------------------------
local biome_lists = setmetatable({}, {__mode = "k"})
local function biome_list(list)
    if type(list) ~= "table" then error("a list of biomes (names or ids) expected", 3) end
    local ids = biome_lists[list]
    if ids then return ids end
    ids = {}
    for _, b in ipairs(list) do
        local id = S.biome_id(b)
        if not id then error("no biome \"" .. tostring(b) .. "\"", 3) end
        ids[#ids + 1] = id
    end
    biome_lists[list] = ids
    return ids
end

local Ctx = {}
Ctx.__index = Ctx
-- BiomeProvider.getBiome: id and registry name
function Ctx:biome(x, z) return S.biome(self.dimension, x, z) end
-- BiomeProvider.areBiomesViable(x, z, radius, allowed)
function Ctx:biomes_viable(x, z, radius, list) return S.biomes_viable(self.dimension, x, z, radius, biome_list(list)) end
-- the spacing grid's test (MapGenScatteredFeature, MapGenVillage; averaged: MapGenEndCity and the others)
function Ctx:spaced(spacing, separation, salt, averaged)
    local gx, gz = S.spaced(self.dimension, self.x, self.z, spacing, separation, salt, averaged)
    return gx == self.x and gz == self.z
end
-- World.setRandomSeed(x, z, salt): a Random of its own
function Ctx:random_for(x, z, salt)
    local r = S.random_new()
    S.random_world(r, self.dimension, x, z, salt)
    return r
end
function Ctx:sea_level() return S.sea_level(self.dimension) end

-- World.getSeed into a context: ctx.seed a number (exact up to 2^53), and exactly as ctx.seed_hi, ctx.seed_lo - a Lua
-- number is a double, so a long crosses whole only in halves (random:set_seed(hi, lo) takes them back)
local function seeded(t)
    t.seed, t.seed_hi, t.seed_lo = S.seed(t.dimension)
    return t
end

-- canSpawnStructureAtCoords' context: this.rand seeded for the chunk as recursiveGenerate seeds it
local function new_ctx(d, st, dim, cx, cz)
    S.random_chunk(st.rand, dim, cx, cz)
    return setmetatable(seeded({x = cx, z = cz, dimension = dim, random = st.rand, structure = d.name}), Ctx)
end

local function has_dim(d, dim)
    if not d.dims then return true end
    for _, x in ipairs(d.dims) do if x == dim then return true end end
    return false
end

------------------------------------------------------------------------------------------------------------------------
-- a structure's state in a dimension, MapGenStructureData
------------------------------------------------------------------------------------------------------------------------
-- one <Name>.dat per dimension, in that dimension's data folder (Forge's per-world storage: S.data_path)
local function file_of(d, dim) return d.name end

-- initializeStructureData: the starts in the data file go back into the structure map
local function state_of(d, dim)
    local per = states[d]
    if not per then per = {}; states[d] = per end
    local st = per[dim]
    if st then return st end
    st = {starts = {}, no = {}, dirty = false, rand = S.random_new(), build_rand = S.random_new(), order = S.order_new()}
    per[dim] = st
    local path, read_only = S.data_path(dim, file_of(d, dim))
    st.path, st.read_only = path, read_only
    local list = path and S.struct_read(path)
    if list then
        for _, s in ipairs(list) do
            setmetatable(s, Start)
            s.dimension, s.sizeable = dim, true
            if not s.box then s:update_box() end
            st.starts[key_of(s.x, s.z)] = s
            st.order:put(s.x, s.z)
        end
        S.log(string.format("structures: %d %s start(s) read from %s", #list, d.name, path))
    end
    return st
end

-- structureMap.values(): the starts in fastutil's Long2ObjectOpenHashMap order (gen_structures.c, as vanilla's
-- structures are kept), the list made again only after a start was put
local function in_map_order(st)
    local list = st.listed
    if list then return list end
    list = {}
    local xz = st.order:list()
    for i = 1, #xz, 2 do list[#list + 1] = st.starts[key_of(xz[i], xz[i + 1])] end
    st.listed = list
    return list
end

-- MapStorage.saveAllData for it: every sizeable start, written when one changed
local function save(d, st)
    if not st.dirty or not st.path or st.read_only then return end
    local keys = {}
    for k, s in pairs(st.starts) do if s.sizeable then keys[#keys + 1] = k end end
    table.sort(keys)
    local list = {}
    for i, k in ipairs(keys) do list[i] = st.starts[k] end
    S.struct_write(st.path, list)
    st.dirty = false
end

------------------------------------------------------------------------------------------------------------------------
-- MapGenStructure
------------------------------------------------------------------------------------------------------------------------
local function can_spawn(d, ctx)
    if d.can_spawn then
        local ok, r = call(d.mod, ctx.dimension, d.can_spawn, ctx)
        return ok and r and true or false
    end
    local sp = d.spacing
    if not sp or not ctx:spaced(sp.spacing, sp.separation, sp.salt, sp.averaged) then return false end
    if d.biomes then return S.biomes_viable(ctx.dimension, ctx.x * 16 + 8, ctx.z * 16 + 8, d.biome_radius, d.biomes) end
    return true
end

-- getStructureStart: the mod's start function adds the components
local function make_start(d, dim, cx, cz, ctx)
    local s = setmetatable({x = cx, z = cz, id = d.start_id, pieces = {}, data = {}, dimension = dim, random = ctx.random}, Start)
    local ok = call(d.mod, dim, d.start, s, ctx)
    s:update_box()
    s.sizeable = ok and s.sizeable ~= false and #s.pieces > 0
    s.random = nil
    return s
end

-- generate(world, cx, cz): recursiveGenerate for every chunk within range - a start where canSpawnStructureAtCoords
-- says so, made once
local function ensure_starts(d, st, dim, cx, cz)
    local r = d.range
    for i = cx - r, cx + r do
        for j = cz - r, cz + r do
            local k = key_of(i, j)
            if st.starts[k] == nil and not st.no[k] then
                local ctx = new_ctx(d, st, dim, i, j)
                if can_spawn(d, ctx) then
                    local s = make_start(d, dim, i, j, ctx)
                    st.starts[k] = s
                    st.order:put(i, j)   -- structureMap.put
                    st.listed = nil
                    if s.sizeable then st.dirty = true end   -- setStructureStart
                else
                    st.no[k] = true
                end
            end
        end
    end
end

local function builder(d, p)
    local e = d.pieces[p.type]
    if type(e) == "function" then return e end
    if type(e) == "table" and type(e.build) == "function" then return e.build end
    return d.build
end

-- StructureStart.generateStructure: each piece whose box meets the box being generated, built; one whose build
-- returned false is dropped from the start (addComponentParts returning false)
local function build_start(d, s, dim, clip, rand, cx, cz)
    local i = 1
    while i <= #s.pieces do
        local p = s.pieces[i]
        local keep = true
        if intersects(p.box, clip) then
            local fn = builder(d, p)
            if fn then
                local view = S.view(dim, p.box, p.facing, clip, rand, cx, cz)
                local ok, r = call(d.mod, dim, fn, p, view)
                p.box = S.view_done(view)
                if ok and r == false then keep = false end
            end
        end
        if keep then i = i + 1 else table.remove(s.pieces, i) end
    end
end

-- generateStructure(world, rand, chunk): every sizeable start whose box meets the chunk's (x << 4) + 8 .. + 15,
-- built with rand, in structureMap.values()' order (fastutil's, as for vanilla's structures)
local function generate_structure(d, st, dim, cx, cz, rand)
    local bx, bz = cx * 16 + 8, cz * 16 + 8
    local clip = {bx, 1, bz, bx + 15, 512, bz + 15}
    local list = {}
    for _, s in ipairs(in_map_order(st)) do
        local b = s.box
        if s.sizeable and b and b[4] >= bx and b[1] <= bx + 15 and b[6] >= bz and b[3] <= bz + 15 then list[#list + 1] = s end
    end
    for _, s in ipairs(list) do
        build_start(d, s, dim, clip, rand, cx, cz)
        st.dirty = true   -- setStructureStart
    end
    return #list > 0
end

-- whether a structure starts in the chunk: what the structure map knows, else canSpawnStructureAtCoords
local function spawns_at(d, st, dim, cx, cz)
    local k = key_of(cx, cz)
    if st.starts[k] ~= nil then return true end
    if st.no[k] then return false end
    return can_spawn(d, new_ctx(d, st, dim, cx, cz))
end

-- getNearestStructurePos: the mod's own function, findNearestStructurePosBySpacing for a spaced structure (100 rings),
-- else MapGenMineshaft's outward scan over chunks (locate_range rings); the centre of the chunk, (x << 4) + 8
local function nearest(d, dim, x, z, unexplored)
    local st = state_of(d, dim)
    if d.nearest then
        local ctx = setmetatable(seeded({x = floor(x / 16), z = floor(z / 16), dimension = dim, random = st.rand,
                                         structure = d.name}), Ctx)
        local ok, ox, oz = call(d.mod, dim, d.nearest, ctx, x, z, unexplored and true or false)
        if ok and type(ox) == "number" and type(oz) == "number" then return true, floor(ox), floor(oz) end
        return false
    end
    local cx0, cz0 = floor(x / 16), floor(z / 16)
    local sp = d.spacing
    local rings = sp and 100 or d.locate_range
    for i = 0, rings do
        for j = -i, i do
            local ej = j == -i or j == i
            for k = -i, i do
                if ej or k == -i or k == i then
                    local gx, gz
                    if sp then gx, gz = S.spaced(dim, cx0 + sp.spacing * j, cz0 + sp.spacing * k, sp.spacing, sp.separation, sp.salt, sp.averaged)
                    else gx, gz = cx0 + j, cz0 + k end
                    if spawns_at(d, st, dim, gx, gz) then
                        if not (unexplored and S.chunk_generated(dim, gx, gz)) then return true, gx * 16 + 8, gz * 16 + 8 end
                    elseif i == 0 and sp then break end
                end
            end
            if i == 0 then break end
        end
    end
    return false
end

-- getStructureAt: a sizeable start whose box and one of whose pieces' boxes hold the position (the first in
-- structureMap's order when ordered, any when only whether there is one counts)
local function structure_at(st, x, y, z, ordered)
    local function holds(s)
        if not (s.sizeable and s.box and inside(s.box, x, y, z)) then return false end
        for _, p in ipairs(s.pieces) do if inside(p.box, x, y, z) then return true end end
        return false
    end
    if not ordered then
        for _, s in pairs(st.starts) do if holds(s) then return s end end
        return nil
    end
    for _, s in ipairs(in_map_order(st)) do if holds(s) then return s end end
end
-- isPositionInStructure: a sizeable start's box alone
local function in_bounds(st, x, y, z)
    for _, s in pairs(st.starts) do if s.sizeable and s.box and inside(s.box, x, y, z) then return true end end
    return false
end

------------------------------------------------------------------------------------------------------------------------
-- sc.structures.register / replace
------------------------------------------------------------------------------------------------------------------------
local function spacing_of(sp)
    if sp == nil then return nil end
    if type(sp) ~= "table" then error("spacing = {spacing, separation, salt [, averaged]}", 3) end
    local r = {spacing = sp.spacing or sp[1], separation = sp.separation or sp[2], salt = sp.salt or sp[3]}
    r.averaged = (sp.averaged or sp[4]) and true or false
    if type(r.spacing) ~= "number" or type(r.separation) ~= "number" or type(r.salt) ~= "number"
        or r.spacing <= 0 or r.separation < 0 or r.separation >= r.spacing then
        error("spacing = {spacing, separation, salt [, averaged]}, 0 <= separation < spacing", 3)
    end
    return r
end
local function fn_or_nil(t, k)
    local f = t[k]
    if f ~= nil and type(f) ~= "function" then error(k .. " must be a function", 3) end
    return f
end
local function dims_of(t, what)
    local v = t.dimensions
    if v == nil then return nil end
    if type(v) == "number" then return {v} end
    if type(v) ~= "table" then error(what .. ": dimensions = {ids}", 3) end
    local r = {}
    for i, x in ipairs(v) do r[i] = floor(x) end
    return r
end

local function make_def(t, name)
    local d = {
        name = name, mod = S.cur_mod(), range = floor(t.range or 8), start_id = t.start_id or name,
        can_spawn = fn_or_nil(t, "can_spawn"), start = fn_or_nil(t, "start"), build = fn_or_nil(t, "build"),
        nearest = fn_or_nil(t, "nearest"), pieces = t.pieces or {}, spacing = spacing_of(t.spacing),
        biomes = t.biomes and biome_list(t.biomes), biome_radius = floor(t.biome_radius or 0),
        locate_range = floor(t.locate_range or 100),
        -- a replacement's own MapGenStructure methods, in place of the ones above
        generate = fn_or_nil(t, "generate"), generate_structure = fn_or_nil(t, "generate_structure"),
        is_inside = fn_or_nil(t, "is_inside"), in_bounds = fn_or_nil(t, "in_bounds"), swamp_hut = fn_or_nil(t, "swamp_hut"),
    }
    if type(d.pieces) ~= "table" then error("pieces = {[type] = build or {build = fn}}", 3) end
    if d.range < 0 or d.range > 32 then error("range is 0 .. 32 chunks", 3) end
    return d
end

-- a structure of the mod's own: {name, start, can_spawn | spacing, build | pieces, dimensions = {0}, range = 8, ...}
function sc.structures.register(t)
    need_loading("sc.structures.register")
    if type(t) ~= "table" or type(t.name) ~= "string" or not t.name:match("^[%w_]+$") then
        error("sc.structures.register{name, ...}: a name of letters, digits and _ (data/<name>.dat, /locate <name>)", 2)
    end
    if VANILLA[t.name] or named[t.name] then error("there is a structure named " .. t.name .. " already", 2) end
    if type(t.start) ~= "function" then error("sc.structures.register: start = function(start, ctx) expected", 2) end
    if t.can_spawn == nil and t.spacing == nil then error("sc.structures.register: can_spawn or spacing expected", 2) end
    local d = make_def(t, t.name)
    d.dims = dims_of(t, "sc.structures.register") or {0}
    named[d.name] = d
    -- GameRegistry.registerWorldGenerator(generator, modGenerationWeight): generateWorld runs the generators sorted by
    -- weight, lightest first; one weight keeps the order they were registered in
    d.weight = type(t.weight) == "number" and math.floor(t.weight) or 0
    local at = #own + 1
    while at > 1 and own[at - 1].weight > d.weight do at = at - 1 end
    table.insert(own, at, d)
    for _, dim in ipairs(d.dims) do S.struct_own(dim, d.weight) end
    return d.name
end

-- InitMapGenEvent: kind is the EventType's name; a carver {generate = fn(chunk, ctx)} or {recursive = fn(chunk,
-- ctx)}, a structure as sc.structures.register's table (the name is vanilla's unless given). {} replaces it with
-- nothing.
function sc.structures.replace(kind, t)
    need_loading("sc.structures.replace")
    local ty = TYPES[kind]
    if not ty then
        error("no map generator \"" .. tostring(kind) .. "\" (cave, ravine, nether_cave, village, mineshaft, stronghold, "
              .. "scattered_feature, ocean_monument, woodland_mansion, nether_bridge, end_city)", 2)
    end
    t = t or {}
    if type(t) ~= "table" then error("sc.structures.replace(kind, {...})", 2) end
    local d
    if ty.carver then
        d = {kind = kind, carver = true, mod = S.cur_mod(), generate = fn_or_nil(t, "generate"),
             recursive = fn_or_nil(t, "recursive"), range = floor(t.range or 8)}
    else
        local name = t.name or ty.name
        if type(name) ~= "string" or not name:match("^[%w_]+$") then error("a name of letters, digits and _", 2) end
        if named[name] and named[name] ~= (replacing[ty.id] or {}) then error("there is a structure named " .. name .. " already", 2) end
        d = make_def(t, name)
        d.home = ty.home
        if replacing[ty.id] then named[replacing[ty.id].name] = nil end
        named[name] = d
    end
    d.type, d.kind = ty.id, kind
    d.dims = dims_of(t, "sc.structures.replace")
    if replacing[ty.id] then S.warn("sc.structures.replace: " .. kind .. " was replaced already (by " .. replacing[ty.id].mod .. "); the last one counts") end
    replacing[ty.id] = d
    S.struct_replace(ty.id, d.dims)
end

local function def_named(name)
    local d = named[name]
    if not d then error("no structure \"" .. tostring(name) .. "\"", 3) end
    return d
end
-- the structure map's starts, in its order (structureMap.values())
function sc.structures.starts(name, dim)
    local d = def_named(name)
    local st = state_of(d, dim or cur_dim())
    local out = {}
    for i, s in ipairs(in_map_order(st)) do out[i] = s end
    return out
end
-- getStructureAt
function sc.structures.at(name, x, y, z, dim) return structure_at(state_of(def_named(name), dim or cur_dim()), x, y, z, true) end
-- isInsideStructure
function sc.structures.is_inside(name, x, y, z, dim)
    return structure_at(state_of(def_named(name), dim or cur_dim()), x, y, z) ~= nil
end
-- isPositionInStructure
function sc.structures.in_bounds(name, x, y, z, dim) return in_bounds(state_of(def_named(name), dim or cur_dim()), x, y, z) end
-- getNearestStructurePos -> x, z of the chunk's centre, or nil
function sc.structures.nearest(name, x, z, dim, unexplored)
    local found, ox, oz = nearest(def_named(name), dim or cur_dim(), x, z, unexplored)
    if found then return ox, oz end
end
function sc.structures.list() return sorted_keys(named) end

------------------------------------------------------------------------------------------------------------------------
-- the engine's way in (mod_lua_struct.c)
------------------------------------------------------------------------------------------------------------------------

-- GameRegistry.generateWorld at the end of the chunk's populate, reaching the own structures of one weight (mods.c
-- runs every front end's generators as one list sorted by weight): each, in registration order, with
-- generateWorld's Random for the chunk, makes the starts within range and builds the chunk's share of every start
-- that reaches it (generateStructure's +8 box, the four chunks the populate may write)
function G.struct_generate(dim, cx, cz, weight)
    for _, d in ipairs(own) do
        if d.weight == weight and has_dim(d, dim) then
            local st = state_of(d, dim)
            ensure_starts(d, st, dim, cx, cz)
            S.random_fml(st.build_rand, dim, cx, cz)
            generate_structure(d, st, dim, cx, cz, st.build_rand)
        end
    end
end

-- /locate <name>: 1, x, z; 0 when there is none; -2 for a name that is no own structure
function G.struct_locate(dim, name, x, z)
    local d = named[name]
    if not d or d.type then return -2, 0, 0 end
    if not has_dim(d, dim) then return 0, 0, 0 end
    local found, ox, oz = nearest(d, dim, x, z, false)
    if found then return 1, ox, oz end
    return 0, 0, 0
end

-- a replaced carver: MapGenBase.generate(world, cx, cz, primer) - the mod's generate, or its recursiveGenerate for
-- every chunk within range with this.rand seeded for it
function G.struct_carve(dim, ty, cx, cz)
    local d = replacing[ty]
    if not d or not d.carver then return end
    d.rand = d.rand or S.random_new()
    if d.generate then
        S.random_seed(d.rand, dim)
        call(d.mod, dim, d.generate, S.chunk, seeded({x = cx, z = cz, dimension = dim, random = d.rand}))
    elseif d.recursive then
        local ctx = seeded({origin_x = cx, origin_z = cz, dimension = dim, random = d.rand})
        for i = cx - d.range, cx + d.range do
            for j = cz - d.range, cz + d.range do
                S.random_base(d.rand, dim, i, j)
                ctx.x, ctx.z = i, j
                if not call(d.mod, dim, d.recursive, S.chunk, ctx) then return end
            end
        end
    end
end

-- a replaced structure (gen_structures.c st_modded_op): op 0 generate, 1 generateStructure (with the generator's
-- Random), 2 getNearestStructurePos, 3 isInsideStructure, 4 isPositionInStructure, 5 isSwampHut
function G.struct_op(dim, ty, op, rand, cx, cz, x, y, z, flag)
    local d = replacing[ty]
    if not d or d.carver then return 0, 0, 0, 0 end
    local ctx = seeded({x = cx, z = cz, dimension = dim})
    if op == 0 then
        if d.generate then call(d.mod, dim, d.generate, ctx)
        elseif d.start then ensure_starts(d, state_of(d, dim), dim, cx, cz) end
        return 0, 0, 0, 0
    elseif op == 1 then
        if d.generate_structure then
            local ok, r = call(d.mod, dim, d.generate_structure, ctx, rand)
            return ok and r and 1 or 0, 0, 0, 0
        end
        return generate_structure(d, state_of(d, dim), dim, cx, cz, rand) and 1 or 0, 0, 0, 0
    elseif op == 2 then
        local found, ox, oz = nearest(d, dim, x, z, flag)
        if found then return 1, ox, 64, oz end
        return 0, 0, 0, 0
    elseif op == 3 or op == 4 then
        local f = op == 3 and d.is_inside or d.in_bounds
        if f then
            local ok, r = call(d.mod, dim, f, x, y, z)
            return ok and r and 1 or 0, 0, 0, 0
        end
        local st = state_of(d, dim)
        local r = op == 3 and structure_at(st, x, y, z) or op == 4 and in_bounds(st, x, y, z)
        return r and 1 or 0, 0, 0, 0
    elseif op == 5 and d.swamp_hut then
        local ok, r = call(d.mod, dim, d.swamp_hut, x, y, z)
        return ok and r and 1 or 0, 0, 0, 0
    end
    return 0, 0, 0, 0
end

-- WorldEvent.Save: the data files; Unload: written, and the dimension's structure maps go
on("world", function(dim, op)
    if op == "load" then S.struct_chain(); return end
    for d, per in pairs(states) do
        local st = per[dim]
        if st then
            save(d, st)
            if op == "unload" then per[dim] = nil end
        end
    end
end)
on("lifecycle", function(phase)
    if phase == "ready" then S.struct_chain() end
end)
