-- mod_lua_fluid.lua - [luafluid] Forge's fluid system (net.minecraftforge.fluids) as the sc.fluids API: FluidRegistry,
-- Fluid, FluidStack, FluidTank, the IFluidHandler capability of tile entities and item stacks, FluidUtil, buckets,
-- and BlockFluidClassic / BlockFluidFinite as blocks of a mod's own. Run after mod_lua_sys.lua with its table (G); the
-- C primitives are mod_lua_fluid.c's (__sys.fl_*), which also answer the engine's questions of a fluid block that
-- need no Lua (how full it is, how it pushes entities, its light, its faces).
--
-- A fluid block's flow is Forge's own code, ported line for line: updateTick runs here on every scheduled tick, on
-- the server's thread, reading and writing the world through the primitives - the same reads and writes in the same
-- order, and the same draws of World.rand, as the Java does.
local G = ...
local S, sc, on, call, full, need_loading, copy, sorted_keys, cur_dim =
    G._S, G._sc, G._on, G._call, G._full, G._need_loading, G._copy, G._sorted_keys, G._cur_dim
local bit = bit
local floor, min, max = math.floor, math.min, math.max

local BUCKET_VOLUME = 1000              -- Fluid.BUCKET_VOLUME
local INT_MAX = 2147483647              -- Integer.MAX_VALUE
local SNOW_LAYER = 78

-- what __sys.fl_at says of a block (mod_lua_fluid.c FB_*)
local AIR, LIQUID, BLOCKS_MOVEMENT, SOLID, PORTAL_OR_VOID, REPLACEABLE, BLOCK_LIQUID, FLUID_BLOCK, WATER_MAT, LAVA_MAT =
    1, 2, 4, 8, 16, 32, 64, 128, 256, 512
local function has(bits, b) return bit.band(bits, b) ~= 0 end
local at, set, schedule, notify = S.fl_at, S.fl_set, S.fl_tick, S.fl_notify
local function f32(v) return S.fl_f32(v) end
local function ifloor(v) return floor(v) end   -- MathHelper.floor

-- EnumFacing.Plane.HORIZONTAL in its order (north, east, south, west), and BlockFluidClassic.SIDES (west, east,
-- north, south) with each one's opposite
local HORIZONTAL = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } }
local SIDES = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } }
local SIDE_OPP = { 2, 1, 4, 3 }

local function deep_equal(a, b)
    if a == b then return true end
    if type(a) ~= "table" or type(b) ~= "table" then return false end
    for k, v in pairs(a) do if not deep_equal(v, b[k]) then return false end end
    for k in pairs(b) do if a[k] == nil then return false end end
    return true
end
local function is_empty_table(t) return type(t) ~= "table" or next(t) == nil end

------------------------------------------------------------------------------------------------------------------------
-- FluidRegistry and Fluid
------------------------------------------------------------------------------------------------------------------------
local Fluid = {}
Fluid.__index = Fluid
local fluids, fluid_ids, max_id = {}, {}, 0      -- name -> the default fluid; fluid -> its number
local masters = {}                               -- "mod:name" -> fluid (masterFluidReference: every one registered)
local bucket_items = {}                          -- fluid name -> its bucket item ("mod:name_bucket")
local bucket_of_item = {}                        -- bucket item -> fluid name
local fluid_of_block_id                          -- block id -> fluid (lookupFluidForBlock), built when ids exist
local RARITIES = { common = true, uncommon = true, rare = true, epic = true }

local function new_fluid(def, mod)
    local name = def.name:lower()
    local f = setmetatable({
        name = name, unlocalized = def.unlocalized or def.name, mod = mod,
        still = def.still, flowing = def.flowing, overlay = def.overlay,
        luminosity = def.luminosity or 0, density = def.density or 1000, temperature = def.temperature or 300,
        viscosity = def.viscosity or 1000, gaseous = def.gaseous and true or false, rarity = def.rarity or "common",
        color = def.color or 0xFFFFFFFF, fill_sound_name = def.fill_sound, empty_sound_name = def.empty_sound,
        display_name = def.display_name,
    }, Fluid)
    return f
end

-- Fluid.getUnlocalizedName: "fluid." and the name it was given (setUnlocalizedName)
function Fluid:unlocalized_name() return "fluid." .. self.unlocalized end
function Fluid:localized_name() return self.display_name or self:unlocalized_name() end
-- getFillSound / getEmptySound: a lava block's when its block is lava, a water bucket's otherwise
function Fluid:fill_sound()
    if self.fill_sound_name then return self.fill_sound_name end
    return self.block_material == "lava" and "item.bucket.fill_lava" or "item.bucket.fill"
end
function Fluid:empty_sound()
    if self.empty_sound_name then return self.empty_sound_name end
    return self.block_material == "lava" and "item.bucket.empty_lava" or "item.bucket.empty"
end
function Fluid:placeable() return self.block ~= nil end                  -- canBePlacedInWorld
function Fluid:lighter_than_air()                                         -- isLighterThanAir
    local b = self.block and G._fluid_blocks[self.block]
    return (b and b.density or self.density) <= 0
end
-- doesVaporize: a fluid whose block is of water's material boils away in the Nether
function Fluid:does_vaporize(stack) return self.block ~= nil and self.block_material == "water" end
function Fluid:vaporize(player, x, y, z, stack) S.fl_vaporize(x, y, z, player) end
function Fluid:id() return fluid_ids[self] end
-- setBlock: the first block linked stays (Forge warns of the second)
function Fluid:set_block(name, material)
    if self.block == nil or self.block == name then
        self.block, self.block_material = name, material or self.block_material
        fluid_of_block_id = nil
    else
        S.warn(("A mod has attempted to assign Block %s to the Fluid '%s' but this Fluid has already been linked to the Block %s. You may have duplicate Fluid Blocks as a result. It *may* be possible to configure your mods to avoid this.")
            :format(name, self.name, self.block))
    end
    return self
end
Fluid.__tostring = function(f) return "Fluid(" .. f.name .. ")" end

-- FluidRegistry.registerFluid: false when the name is taken (the first fluid of a name is its default)
local function register_fluid(f, mod)
    masters[(mod or "minecraft") .. ":" .. f.name] = f
    if fluids[f.name] then return false end
    fluids[f.name] = f
    max_id = max_id + 1
    fluid_ids[f] = max_id
    fluid_of_block_id = nil
    return true
end

-- FluidRegistry.WATER and LAVA, the first two, as Forge registers them
local WATER = new_fluid({ name = "water", still = "blocks/water_still", flowing = "blocks/water_flow",
                          overlay = "blocks/water_overlay", unlocalized = "tile.water" }, "minecraft")
WATER.block, WATER.block_material = "minecraft:water", "water"
local LAVA = new_fluid({ name = "lava", still = "blocks/lava_still", flowing = "blocks/lava_flow", luminosity = 15,
                         density = 3000, viscosity = 6000, temperature = 1300, unlocalized = "tile.lava" }, "minecraft")
LAVA.block, LAVA.block_material = "minecraft:lava", "lava"
register_fluid(WATER, "minecraft")
register_fluid(LAVA, "minecraft")

local function fluid_arg(f)
    if type(f) == "string" then return fluids[f:lower()] end
    if getmetatable(f) == Fluid then return fluids[f.name] end   -- the default of its name, as the delegate gives
    return nil
end

------------------------------------------------------------------------------------------------------------------------
-- FluidStack
------------------------------------------------------------------------------------------------------------------------
local FluidStack = {}
FluidStack.__index = FluidStack

-- new FluidStack(fluid, amount [, tag]); nil for a fluid that is not registered (getFluidStack's null)
local function fstack(fluid, amount, tag)
    local f = fluid_arg(fluid)
    if not f then return nil end
    return setmetatable({ fluid = f, amount = floor(tonumber(amount) or 0), tag = tag and copy(tag) or nil }, FluidStack)
end
local function is_fstack(v) return getmetatable(v) == FluidStack end

function FluidStack:name() return self.fluid.name end
function FluidStack:copy() return fstack(self.fluid, self.amount, self.tag) end
function FluidStack:localized_name() return self.fluid:localized_name(self) end
function FluidStack:unlocalized_name() return self.fluid:unlocalized_name(self) end
-- isFluidEqual: the same fluid and the same tag; an item stack is compared by what it contains
local get_fluid_contained
function FluidStack:is_fluid_equal(other)
    if other ~= nil and not is_fstack(other) and type(other) == "table" then other = get_fluid_contained(other) end
    if not is_fstack(other) then return false end
    if self.fluid ~= other.fluid then return false end
    if self.tag == nil then return other.tag == nil end
    return other.tag ~= nil and deep_equal(self.tag, other.tag)
end
function FluidStack:contains_fluid(other) return is_fstack(other) and self:is_fluid_equal(other) and self.amount >= other.amount end
function FluidStack:is_identical(other) return self:is_fluid_equal(other) and self.amount == other.amount end
-- writeToNBT: {FluidName, Amount [, Tag]}
function FluidStack:write(t)
    t = t or {}
    t.FluidName = self.fluid.name
    t.Amount = self.amount
    if self.tag ~= nil then t.Tag = copy(self.tag) end
    return t
end
FluidStack.__tostring = function(s) return s.amount .. "mB " .. s.fluid.name end

-- loadFluidStackFromNBT: nil without a FluidName of a registered fluid
local function load_stack(t)
    if type(t) == "userdata" then t = t:table() end
    if type(t) ~= "table" or type(t.FluidName) ~= "string" then return nil end
    local f = fluids[t.FluidName]
    if not f then return nil end
    local s = fstack(f, tonumber(t.Amount) or 0)
    if t.Tag ~= nil then s.tag = copy(t.Tag) end
    return s
end

------------------------------------------------------------------------------------------------------------------------
-- FluidEvent: the filling and draining a tank tied to a tile tells
------------------------------------------------------------------------------------------------------------------------
local fluid_listeners = { filling = {}, draining = {}, spilled = {}, motion = {} }
local function fire_fluid_event(kind, fluid, tile, tank, amount)
    local l = fluid_listeners[kind]
    if not l[1] then return end
    local e = { fluid = fluid and fluid:copy(), x = tile.x, y = tile.y, z = tile.z, dimension = tile.dimension,
                tank = tank, amount = amount }
    for _, h in ipairs(l) do call(h.mod, tile.dimension, h.fn, e) end
end

------------------------------------------------------------------------------------------------------------------------
-- FluidTank, and the templates of IFluidHandler
------------------------------------------------------------------------------------------------------------------------
-- IFluidTankProperties: {contents, capacity, can_fill, can_drain}
local function props(contents, capacity, can_fill, can_drain)
    return { contents = contents and contents:copy() or nil, capacity = capacity,
             can_fill = can_fill ~= false, can_drain = can_drain ~= false }
end

local Tank = {}
Tank.__index = Tank

-- the tank's saved form (writeToNBT) kept in the store table: a tile's data keeps the tank with the chunk
local function tank_store(self)
    local st = self.store
    if not st then return end
    for k in pairs(st) do st[k] = nil end
    if self.fluid_ then self.fluid_:write(st) else st.Empty = "" end
end
function Tank:read(t)                                          -- readFromNBT
    if type(t) == "userdata" then t = t:table() end
    if type(t) == "table" and t.Empty == nil then self.fluid_ = load_stack(t) else self.fluid_ = nil end
    tank_store(self)
    return self
end
function Tank:write(t)                                         -- writeToNBT
    t = t or {}
    if self.fluid_ then self.fluid_:write(t) else t.Empty = "" end
    return t
end
function Tank:fluid() return self.fluid_ end
function Tank:set_fluid(s) self.fluid_ = s; tank_store(self) end
function Tank:amount() return self.fluid_ and self.fluid_.amount or 0 end
function Tank:capacity() return self.capacity_ end
function Tank:set_capacity(c) self.capacity_ = c end
function Tank:set_tile(tile) self.tile = tile; return self end
function Tank:info() return { fluid = self.fluid_ and self.fluid_:copy(), capacity = self.capacity_ } end
function Tank:properties() return { props(self.fluid_, self.capacity_, self:can_fill(), self:can_drain()) } end
function Tank:can_fill() return self.can_fill_ end
function Tank:can_drain() return self.can_drain_ end
function Tank:set_can_fill(b) self.can_fill_ = b and true or false end
function Tank:set_can_drain(b) self.can_drain_ = b and true or false end
function Tank:can_fill_type(s) return self:can_fill() end
function Tank:can_drain_type(s) return s ~= nil and self:can_drain() end
function Tank:changed() tank_store(self); if self.on_change then self:on_change() end end   -- onContentsChanged

function Tank:fill(resource, do_fill)
    if not self:can_fill_type(resource) then return 0 end
    return self:fill_internal(resource, do_fill)
end
function Tank:fill_internal(resource, do_fill)
    if not is_fstack(resource) or resource.amount <= 0 then return 0 end
    local f = self.fluid_
    if not do_fill then
        if f == nil then return min(self.capacity_, resource.amount) end
        if not f:is_fluid_equal(resource) then return 0 end
        return min(self.capacity_ - f.amount, resource.amount)
    end
    if f == nil then
        self.fluid_ = fstack(resource.fluid, min(self.capacity_, resource.amount), resource.tag)
        self:changed()
        if self.tile then fire_fluid_event("filling", self.fluid_, self.tile, self, self.fluid_.amount) end
        return self.fluid_.amount
    end
    if not f:is_fluid_equal(resource) then return 0 end
    local filled = self.capacity_ - f.amount
    if resource.amount < filled then
        f.amount = f.amount + resource.amount
        filled = resource.amount
    else
        f.amount = self.capacity_
    end
    self:changed()
    if self.tile then fire_fluid_event("filling", f, self.tile, self, filled) end
    return filled
end
-- drain(resource, doDrain) and drain(maxDrain, doDrain), told apart by the argument
function Tank:drain(what, do_drain)
    if not self:can_drain_type(self.fluid_) then return nil end
    return self:drain_internal(what, do_drain)
end
function Tank:drain_internal(what, do_drain)
    if type(what) ~= "number" then
        if not is_fstack(what) or not what:is_fluid_equal(self.fluid_) then return nil end
        what = what.amount
    end
    local f = self.fluid_
    if f == nil or what <= 0 then return nil end
    local drained = min(what, f.amount)
    local out = fstack(f.fluid, drained, f.tag)
    if do_drain then
        f.amount = f.amount - drained
        if f.amount <= 0 then self.fluid_ = nil end
        self:changed()
        if self.tile then fire_fluid_event("draining", self.fluid_, self.tile, self, drained) end
    end
    return out
end

-- sc.fluids.tank(capacity [, store [, stack]]): a FluidTank; store, a table (a tile's data), keeps its saved form
local function new_tank(capacity, store, stack)
    local t = setmetatable({ capacity_ = capacity or 0, can_fill_ = true, can_drain_ = true, store = store }, Tank)
    if type(store) == "table" and next(store) ~= nil then t:read(store)
    else t.fluid_ = stack; tank_store(t) end
    return t
end

local handlers = {}
-- EmptyFluidHandler: one tank of nothing that takes and gives nothing
function handlers.empty()
    return { properties = function() return { props(nil, 0, false, false) } end,
             fill = function() return 0 end, drain = function() return nil end }
end
-- VoidFluidHandler: takes everything, gives nothing
function handlers.void()
    return { properties = function() return { props(nil, INT_MAX, true, false) } end,
             fill = function(_, r) return r and r.amount or 0 end, drain = function() return nil end }
end
-- FluidHandlerConcatenate: the handlers in turn
function handlers.concatenate(...)
    local subs = { ... }
    if #subs == 1 and getmetatable(subs[1]) == nil and subs[1][1] then subs = subs[1] end
    local h = {}
    function h:properties()
        local out = {}
        for _, s in ipairs(subs) do for _, p in ipairs(s:properties()) do out[#out + 1] = p end end
        return out
    end
    function h:fill(resource, do_fill)
        if not is_fstack(resource) or resource.amount <= 0 then return 0 end
        resource = resource:copy()
        local total = 0
        for _, s in ipairs(subs) do
            local n = s:fill(resource, do_fill)
            total = total + n
            resource.amount = resource.amount - n
            if resource.amount <= 0 then break end
        end
        return total
    end
    function h:drain(what, do_drain)
        if type(what) ~= "number" then
            if not is_fstack(what) or what.amount <= 0 then return nil end
            local resource, total = what:copy(), nil
            for _, s in ipairs(subs) do
                local d = s:drain(resource, do_drain)
                if d then
                    if total == nil then total = d else total.amount = total.amount + d.amount end
                    resource.amount = resource.amount - d.amount
                    if resource.amount <= 0 then break end
                end
            end
            return total
        end
        if what == 0 then return nil end
        local total
        for _, s in ipairs(subs) do
            if total == nil then
                total = s:drain(what, do_drain)
                if total then what = what - total.amount end
            else
                local c = total:copy()
                c.amount = what
                local d = s:drain(c, do_drain)
                if d then total.amount = total.amount + d.amount; what = what - d.amount end
            end
            if what <= 0 then break end
        end
        return total
    end
    return h
end

------------------------------------------------------------------------------------------------------------------------
-- BlockFluidBase, BlockFluidClassic, BlockFluidFinite
------------------------------------------------------------------------------------------------------------------------
local FB = {}
FB.__index = FB
local fluid_blocks, fluid_block_order, by_id = {}, {}, {}   -- name -> block; ids once settled
G._fluid_blocks = fluid_blocks

-- BlockFluidBase.defaultDisplacements: what no fluid washes away
local DEFAULT_DISPLACEMENTS = {
    "wooden_door", "spruce_door", "birch_door", "jungle_door", "acacia_door", "dark_oak_door", "trapdoor",
    "iron_trapdoor", "fence", "spruce_fence", "birch_fence", "jungle_fence", "dark_oak_fence", "acacia_fence",
    "nether_brick_fence", "fence_gate", "spruce_fence_gate", "birch_fence_gate", "jungle_fence_gate",
    "dark_oak_fence_gate", "acacia_fence_gate", "wooden_pressure_plate", "stone_pressure_plate",
    "light_weighted_pressure_plate", "heavy_weighted_pressure_plate", "ladder", "iron_bars", "glass_pane",
    "stained_glass_pane", "portal", "end_portal", "cobblestone_wall", "barrier", "standing_banner", "wall_banner",
    "cake", "iron_door", "standing_sign", "wall_sign", "reeds",
}

-- the ids exist once the registries are frozen: the blocks' numbers to C, the displacements by id
local settled = false
local function settle()
    if settled then return true end
    local any = false
    for _, name in ipairs(fluid_block_order) do
        local b = fluid_blocks[name]
        local id = S.fl_block_id(name)
        if id then
            b.id = id
            by_id[id] = b
            S.fl_block(id, b.finite, b.quanta, b.density, b.light)
            b.disp = {}
            for _, n in ipairs(DEFAULT_DISPLACEMENTS) do
                local did = S.fl_block_id("minecraft:" .. n)
                if did then b.disp[did] = false end
            end
            for n, v in pairs(b.displacements) do
                local did = S.fl_block_id(n)
                if did then b.disp[did] = v and true or false else S.warn("sc.fluids.block " .. name .. ": no block " .. n .. " to displace") end
            end
            any = true
        end
    end
    if any then settled = true end
    return settled
end
G._fluid_settle = settle

-- lookupFluidForBlock, by block id: flowing water and lava are their still blocks' fluid
local function fluid_for_id(id)
    if not fluid_of_block_id then
        fluid_of_block_id = {}
        for _, f in pairs(fluids) do
            local bid = f.block and S.fl_block_id(f.block)
            if bid then fluid_of_block_id[bid] = f end
        end
        fluid_of_block_id[8], fluid_of_block_id[10] = fluid_of_block_id[9], fluid_of_block_id[11]
    end
    return fluid_of_block_id[id]
end

-- BlockFluidBase.getDensity(world, pos): a fluid block's own, a fluid's, else Integer.MAX_VALUE
local function density_at(x, y, z)
    local id, _, bits = at(x, y, z)
    local b = by_id[id]
    if b then return b.density end
    if has(bits, FLUID_BLOCK) then
        local f = fluid_for_id(id)
        return f and f.density or 1000        -- another front end's IFluidBlock: a Fluid's default density
    end
    if has(bits, BLOCK_LIQUID) then
        if has(bits, WATER_MAT) then return WATER.density end
        if has(bits, LAVA_MAT) then return LAVA.density end
    end
    return INT_MAX
end
local function temperature_at(x, y, z)
    local id, _, bits = at(x, y, z)
    local b = by_id[id]
    if b then return b.temperature end
    if has(bits, FLUID_BLOCK) then local f = fluid_for_id(id); return f and f.temperature or 300 end
    if has(bits, BLOCK_LIQUID) then
        if has(bits, WATER_MAT) then return WATER.temperature end
        if has(bits, LAVA_MAT) then return LAVA.temperature end
    end
    return INT_MAX
end

-- canDisplace
function FB:can_displace(x, y, z)
    local id, _, bits = at(x, y, z)
    if has(bits, AIR) then return true end
    if id == self.id then return false end
    local d = self.disp and self.disp[id]
    if d ~= nil then return d end
    if has(bits, BLOCKS_MOVEMENT) or has(bits, PORTAL_OR_VOID) then return false end
    local density = density_at(x, y, z)
    if density == INT_MAX then return true end
    return self.density > density
end
-- displaceIfPossible: what is washed away drops as its block does (a snow layer, vanilla's odd one, does not)
function FB:displace_if_possible(x, y, z)
    local ok = self:can_displace(x, y, z)
    if ok then
        local id, _, bits = at(x, y, z)
        if not has(bits, AIR) and not has(bits, LIQUID) and not has(bits, FLUID_BLOCK) and id ~= SNOW_LAYER then
            S.fl_drop(x, y, z)
        end
    end
    return ok
end
function FB:set_displacement(block, can) self.displacements[block] = can; if self.disp then local id = S.fl_block_id(block); if id then self.disp[id] = can end end end

-- getQuantaValue
function FB:quanta_value(x, y, z)
    local id, meta, bits = at(x, y, z)
    if has(bits, AIR) then return 0 end
    if id ~= self.id then return -1 end
    if self.finite then return meta + 1 end
    return self.quanta - meta
end
function FB:quanta_below(x, y, z, below)
    local q = self:quanta_value(x, y, z)
    if q >= below then return -1 end
    return q
end
function FB:quanta_above(x, y, z, above)
    local q = self:quanta_value(x, y, z)
    if q <= above then return -1 end
    return q
end
function FB:quanta_percentage(x, y, z) return f32(self:quanta_value(x, y, z) / self.quanta) end
function FB:has_vertical_flow(x, y, z) return (at(x, y - self.dir, z)) == self.id end
function FB:effective_quanta(x, y, z)
    local q = self:quanta_value(x, y, z)
    if q > 0 and q < self.quanta and self:has_vertical_flow(x, y, z) then return self.quanta end
    return q
end
function FB:filled_percentage(x, y, z) return S.fl_filled(x, y, z, self.id) end
function FB:flow_vector(x, y, z) return S.fl_flow(x, y, z, self.id) end
function FB:max_render_height_meta() return self.finite and self.quanta - 1 or 0 end

-- FluidUtil.destroyBlockOnFluidPlacement
local function destroy_on_placement(x, y, z)
    local _, remote = S.fl_world()
    if remote then return end
    local _, _, bits = at(x, y, z)
    if (not has(bits, SOLID) or has(bits, REPLACEABLE)) and not has(bits, LIQUID) then S.fl_destroy(x, y, z, true) end
end

---------------------------------------------------------------- BlockFluidClassic
function FB:is_source(x, y, z)
    local id, meta = at(x, y, z)
    return id == self.id and meta == 0
end
function FB:can_flow_into(x, y, z) return (at(x, y, z)) == self.id or self:can_displace(x, y, z) end
function FB:is_flowing_vertically(x, y, z)
    return (at(x, y + self.dir, z)) == self.id or ((at(x, y, z)) == self.id and self:can_flow_into(x, y + self.dir, z))
end
function FB:larger_quanta(x, y, z, compare)
    local q = self:effective_quanta(x, y, z)
    if q <= 0 then return compare end
    return q >= compare and q or compare
end
function FB:flow_into(x, y, z, meta)
    if meta < 0 then return end
    if self:displace_if_possible(x, y, z) then set(x, y, z, self.id, meta, 3) end
end
function FB:flow_cost(x, y, z, depth, side)
    local cost = 1000
    for adj = 1, 4 do
        if adj ~= SIDE_OPP[side] then
            local x2, z2 = x + SIDES[adj][1], z + SIDES[adj][2]
            if self:can_flow_into(x2, y, z2) and not self:is_source(x2, y, z2) then
                if self:can_flow_into(x2, y + self.dir, z2) then return depth end
                if depth < floor(self.quanta / 2) then cost = min(cost, self:flow_cost(x2, y, z2, depth + 1, adj)) end
            end
        end
    end
    return cost
end
function FB:optimal_flow_directions(x, y, z)
    local cost = {}
    for side = 1, 4 do
        cost[side] = 1000
        local x2, z2 = x + SIDES[side][1], z + SIDES[side][2]
        if self:can_flow_into(x2, y, z2) and not self:is_source(x2, y, z2) then
            if self:can_flow_into(x2, y + self.dir, z2) then cost[side] = 0
            else cost[side] = self:flow_cost(x2, y, z2, 1, side) end
        end
    end
    local m = min(cost[1], cost[2], cost[3], cost[4])
    return { cost[1] == m, cost[2] == m, cost[3] == m, cost[4] == m }
end
-- ForgeEventFactory.canCreateFluidSource: the block's create_source(ctx) may answer (CreateFluidSourceEvent)
function FB:can_create_source(x, y, z)
    if self.create_source then
        local ok, r = call(self.mod, nil, self.create_source, { x = x, y = y, z = z, block = self.name })
        if ok and r ~= nil then return r and true or false end
    end
    return self.can_create_sources
end

function FB:classic_tick(x, y, z)
    local id, level = at(x, y, z)
    if id ~= self.id then return end
    local q, dir = self.quanta, self.dir
    local remaining = q - level
    local exp = -101
    -- check adjacent block levels if non-source
    if remaining < q then
        local sources = 0
        if self:can_create_source(x, y, z) then
            for i = 1, 4 do if self:is_source(x + HORIZONTAL[i][1], y, z + HORIZONTAL[i][2]) then sources = sources + 1 end end
        end
        local _, _, ubits = at(x, y + dir, z)
        if sources >= 2 and (has(ubits, SOLID) or self:is_source(x, y + dir, z)) then
            exp = q                                            -- a new source block
        elseif self:has_vertical_flow(x, y, z) then
            exp = q - 1                                        -- vertical flow into the block
        else
            local mq = -100
            for i = 1, 4 do mq = self:larger_quanta(x + HORIZONTAL[i][1], y, z + HORIZONTAL[i][2], mq) end
            exp = mq - 1
        end
        -- decay
        if exp ~= remaining then
            remaining = exp
            if exp <= 0 then
                set(x, y, z, 0, 0, 3)
            else
                set(x, y, z, self.id, q - exp, 2)
                schedule(x, y, z, self.id, self.tick_rate)
                notify(x, y, z, self.id)
            end
        end
    end
    -- flow vertically if possible
    if self:can_displace(x, y + dir, z) then
        self:flow_into(x, y + dir, z, 1)
        return
    end
    -- flow outward if possible
    local flow_meta = q - remaining + 1
    if flow_meta >= q then return end
    if self:is_source(x, y, z) or not self:is_flowing_vertically(x, y, z) then
        if self:has_vertical_flow(x, y, z) then flow_meta = 1 end
        local to = self:optimal_flow_directions(x, y, z)
        for i = 1, 4 do
            if to[i] then self:flow_into(x + SIDES[i][1], y, z + SIDES[i][2], flow_meta) end
        end
    end
end

---------------------------------------------------------------- BlockFluidFinite
function FB:try_flow_vertically(x, y, z, amount)
    local q = self.quanta
    local oy = y + self.dir
    if oy < 0 or oy >= 256 then
        set(x, y, z, 0, 0, 3)
        return 0
    end
    local a = self:quanta_below(x, oy, z, q)
    if a >= 0 then
        a = a + amount
        if a > q then
            set(x, oy, z, self.id, q - 1, 3)
            schedule(x, oy, z, self.id, self.tick_rate)
            return a - q
        elseif a > 0 then
            set(x, oy, z, self.id, a - 1, 3)
            schedule(x, oy, z, self.id, self.tick_rate)
            set(x, y, z, 0, 0, 3)
            return 0
        end
        return amount
    end
    local other = density_at(x, oy, z)
    if other == INT_MAX then
        if self:displace_if_possible(x, oy, z) then
            set(x, oy, z, self.id, amount - 1, 3)
            schedule(x, oy, z, self.id, self.tick_rate)
            set(x, y, z, 0, 0, 3)
            return 0
        end
        return amount
    end
    if (self.dir < 0 and other < self.density) or (self.dir > 0 and other > self.density) then
        -- swap
        local oid, ometa = at(x, oy, z)
        set(x, oy, z, self.id, amount - 1, 3)
        set(x, y, z, oid, ometa, 3)
        schedule(x, oy, z, self.id, self.tick_rate)
        schedule(x, y, z, oid, S.fl_tick_rate(oid))
        return 0
    end
    return amount
end

function FB:finite_tick(x, y, z)
    local id, level = at(x, y, z)
    if id ~= self.id then return end
    local changed = false
    local remaining = level + 1
    -- flow vertically if possible
    local prev = remaining
    remaining = self:try_flow_vertically(x, y, z, remaining)
    if remaining < 1 then
        return
    elseif remaining ~= prev then
        changed = true
        if remaining == 1 then
            set(x, y, z, self.id, remaining - 1, 2)
            return
        end
    elseif remaining == 1 then
        return
    end
    -- flow out if possible
    local lower = remaining - 1
    local total, count = remaining, 1
    for i = 1, 4 do
        local ox, oz = x + HORIZONTAL[i][1], z + HORIZONTAL[i][2]
        if self:displace_if_possible(ox, y, oz) then set(ox, y, oz, 0, 0, 3) end
        local qv = self:quanta_below(ox, y, oz, lower)
        if qv >= 0 then
            count = count + 1
            total = total + qv
        end
    end
    if count == 1 then
        if changed then set(x, y, z, self.id, remaining - 1, 2) end
        return
    end
    local each = floor(total / count)
    local rem = total % count
    for i = 1, 4 do
        local ox, oz = x + HORIZONTAL[i][1], z + HORIZONTAL[i][2]
        local qv = self:quanta_below(ox, y, oz, lower)
        if qv >= 0 then
            local nq = each
            if rem == count or (rem > 1 and S.fl_rand(count - rem) ~= 0) then
                nq = nq + 1
                rem = rem - 1
            end
            if nq ~= qv then
                if nq == 0 then set(ox, y, oz, 0, 0, 3)
                else set(ox, y, oz, self.id, nq - 1, 2) end
                schedule(ox, y, oz, self.id, self.tick_rate)
            end
            count = count - 1
        end
    end
    if rem > 0 then each = each + 1 end
    if each >= 1 then set(x, y, z, self.id, each - 1, 2) else set(x, y, z, 0, 0, 3) end
end

---------------------------------------------------------------- IFluidBlock: place, drain, canDrain
function FB:place(x, y, z, stack, do_place)
    if self.finite then
        local id, meta = at(x, y, z)
        local qa = f32(BUCKET_VOLUME / self.quanta)
        local closest, quanta = BUCKET_VOLUME, self.quanta
        if stack.amount < closest then
            closest = ifloor(f32(qa * ifloor(f32(stack.amount / qa))))
            quanta = ifloor(f32(closest / qa))
        end
        if id == self.id then
            local existing = meta + 1
            local missing = self.quanta - existing
            closest = min(closest, ifloor(f32(missing * qa)))
            quanta = min(quanta + existing, self.quanta)
        end
        if quanta < 1 or quanta > 16 then return 0 end
        if do_place then
            destroy_on_placement(x, y, z)
            set(x, y, z, self.id, quanta - 1, 11)
        end
        return closest
    end
    if stack.amount < BUCKET_VOLUME then return 0 end
    if do_place then
        destroy_on_placement(x, y, z)
        set(x, y, z, self.id, 0, 11)
    end
    return BUCKET_VOLUME
end
function FB:drain(x, y, z, do_drain)
    if self.finite then
        local s = fstack(self.fluid, ifloor(f32(self:quanta_percentage(x, y, z) * BUCKET_VOLUME)))
        if do_drain then set(x, y, z, 0, 0, 3) end
        return s
    end
    if not self:is_source(x, y, z) then return nil end
    if do_drain then set(x, y, z, 0, 0, 3) end
    return self.stack:copy()
end
function FB:can_drain(x, y, z) return self.finite or self:is_source(x, y, z) end

---------------------------------------------------------------- ModelFluid: the model built per position
local X4, Z4 = { [0] = 0, 0, 1, 1 }, { [0] = 0, 1, 1, 0 }
local EPS = 1e-3
local NORMAL = { down = { 0, -1, 0 }, up = { 0, 1, 0 }, north = { 0, 0, -1 }, south = { 0, 0, 1 }, west = { -1, 0, 0 }, east = { 1, 0, 0 } }
local OPPOSITE = { down = "up", up = "down" }
local H_INDEX = { south = 0, west = 1, north = 2, east = 3 }   -- EnumFacing.getHorizontalIndex
local SIDE_ORDER = { [0] = "west", "south", "east", "north" }   -- getHorizontal((5 - i) % 4)

local function build_quad(side, sprite, flip, offset, xs, ys, zs, us, vs)
    local n, v = NORMAL[side], {}
    for i = 0, 3 do
        local k = flip and 3 - i or i
        local x, y, z = xs(k), ys(k), zs(k)
        if offset then x, y, z = x - n[1] * EPS, y - n[2] * EPS, z - n[3] * EPS end
        v[#v + 1] = x; v[#v + 1] = y; v[#v + 1] = z; v[#v + 1] = us(k); v[#v + 1] = vs(k)
    end
    return { sprite = sprite, face = side, cull = side, tint = 0, vertices = v }
end

-- BakedFluid.buildQuads: corners quantised to 1/864, the flow to a degree, as ModelFluid's cache key keeps them
local function fluid_quads(fluid, ext)
    local corners = ext and ext.corners or { 8 / 9, 8 / 9, 8 / 9, 8 / 9 }
    local flow = ext and ext.flow or -1000
    local overlays = ext and ext.overlays or {}
    local gas = fluid.gaseous
    local still, flowing, overlay = fluid.still, fluid.flowing, fluid.overlay
    local y, full = {}, true
    for i = 0, 3 do
        local value = floor(corners[i + 1] * 864 + 0.5) / 864
        if value < 1 then full = false end
        y[i] = gas and 1 - value or value
    end
    local flow_round = max(-1000, min(1000, floor(math.deg(flow) + 0.5)))
    local flowing_now = flow_round > -1000
    local fl = flowing_now and math.rad(flow_round) or 0
    local top_sprite = flowing_now and flowing or still
    local scale = flowing_now and 4 or 8
    local c, s = math.cos(fl) * scale, math.sin(fl) * scale
    local quads = {}
    local top = gas and "down" or "up"
    local function uv(i) return c * (X4[i] * 2 - 1) + s * (Z4[i] * 2 - 1) end
    local tx, ty, tz = function(i) return X4[i] end, function(i) return y[i] end, function(i) return Z4[i] end
    local tu, tv = function(i) return 8 + uv(i) end, function(i) return 8 + uv((i + 1) % 4) end
    quads[#quads + 1] = build_quad(top, top_sprite, gas, false, tx, ty, tz, tu, tv)
    if not full then quads[#quads + 1] = build_quad(top, top_sprite, not gas, true, tx, ty, tz, tu, tv) end
    local bottom = OPPOSITE[top]
    quads[#quads + 1] = build_quad(bottom, still, gas, false, function(i) return Z4[i] end, function() return gas and 1 or 0 end,
                                   function(i) return X4[i] end, function(i) return Z4[i] * 16 end, function(i) return X4[i] * 16 end)
    for i = 0, 3 do
        local side = SIDE_ORDER[i]
        local use_overlay = overlay ~= nil and overlays[H_INDEX[side] + 1]
        local sx = function(j) return X4[(i + X4[j]) % 4] end
        local sy = function(j) if Z4[j] == 0 then return gas and 1 or 0 end return y[(i + X4[j]) % 4] end
        local sz = function(j) return Z4[(i + X4[j]) % 4] end
        local su = function(j) return X4[j] * 8 end
        local sv = function(j) return (gas and sy(j) or 1 - sy(j)) * 8 end
        if not use_overlay then quads[#quads + 1] = build_quad(side, flowing, gas, true, sx, sy, sz, su, sv) end
        quads[#quads + 1] = build_quad(side, use_overlay and overlay or flowing, not gas, false, sx, sy, sz, su, sv)
    end
    return quads
end

-- getExtendedState: the flow direction, the corners and the overlays (mod_lua_fluid.c works them out)
local function extended(b, ctx)
    local flow, c0, c1, c2, c3, o0, o1, o2, o3 = S.fl_extended(ctx.x, ctx.y, ctx.z)
    if not flow then return nil end
    return { flow = flow, corners = { c0, c1, c2, c3 }, overlays = { o0, o1, o2, o3 } }
end

---------------------------------------------------------------- sc.fluids.block
local KINDS = { classic = true, finite = true }
-- the fields sc.fluids.block takes that are its own; the rest go to sc.blocks.register as they are
local OWN = { fluid = true, kind = true, quanta = true, can_create_sources = true, density = true, temperature = true,
              max_scaled_light = true, displacements = true, create_source = true, stack_amount = true }

local function fluid_block(def)
    need_loading("sc.fluids.block")
    if type(def) ~= "table" then error("sc.fluids.block{name, fluid, kind = \"classic\" | \"finite\", ...}", 3) end
    local f = fluid_arg(def.fluid)
    if not f then error("sc.fluids.block: no fluid " .. tostring(def.fluid and (def.fluid.name or def.fluid)), 3) end
    local kind = def.kind or "classic"
    if not KINDS[kind] then error("sc.fluids.block: kind is classic or finite", 3) end
    local mod = S.cur_mod()
    local name = full(def.name or f.name)
    local quanta = floor(def.quanta or 8)
    if quanta > 16 or quanta < 1 then quanta = 8 end
    local density = def.density or f.density
    if density == 0 then density = 1 end
    local tick_rate = def.tick_rate or floor(f.viscosity / 200)
    if tick_rate <= 0 then tick_rate = 20 end
    local material = def.material or "water"
    local b = setmetatable({
        name = name, mod = mod, fluid = f, finite = kind == "finite", quanta = quanta,
        density = density, dir = density > 0 and -1 or 1, temperature = def.temperature or f.temperature,
        tick_rate = tick_rate, light = def.max_scaled_light or f.luminosity,
        can_create_sources = def.can_create_sources and true or false, create_source = def.create_source,
        displacements = {}, material = material,
    }, FB)
    for k, v in pairs(def.displacements or {}) do b.displacements[full(k)] = v and true or false end
    b.stack = fstack(f, def.stack_amount or BUCKET_VOLUME)            -- BlockFluidClassic.stack, what a drain gives
    local d = {}
    for k, v in pairs(def) do if not OWN[k] then d[k] = v end end
    d.name = name:match(":(.*)$")
    d.material = material
    d.opaque = false
    d.full_cube = false
    d.face_shape = "undefined"
    d.passable = true
    d.properties = { level = 16 }
    d.default = { level = b:max_render_height_meta() }
    d.fluid_block = kind
    d.render_layer = def.render_layer or "translucent"
    d.drops, d.drop_count = "minecraft:air", 0
    d.hardness = def.hardness or 100
    d.tick_rate = tick_rate
    d.creative_tab = def.creative_tab or "none"
    d.sound = def.sound or "stone"
    -- onBlockAdded and neighborChanged schedule the tick; updateTick (and randomTick, Block's: setTickRandomly) flows
    local function tick(ctx)
        if not b.id then settle() end
        if b.finite then b:finite_tick(ctx.x, ctx.y, ctx.z) else b:classic_tick(ctx.x, ctx.y, ctx.z) end
    end
    local function wake(ctx)
        if not b.id then settle() end
        if b.id then schedule(ctx.x, ctx.y, ctx.z, b.id, b.tick_rate) end
    end
    d.on_added, d.on_neighbor_changed = wake, wake
    d.on_tick, d.on_random_tick = tick, tick
    d.extended_state = function(ctx) return extended(b, ctx) end
    fluid_blocks[name] = b
    fluid_block_order[#fluid_block_order + 1] = name
    sc.blocks.register(d)
    f:set_block(name, material)
    -- its model, built per position as ModelFluid builds it, with the fluid's colour as the tint
    local tex = {}
    for _, t in ipairs({ f.still, f.flowing, f.overlay }) do if t then tex[#tex + 1] = t end end
    sc.models.block(name, function(state, pos, ext) return fluid_quads(f, ext) end, { dynamic = true, textures = tex })
    if bit.band(f.color, 0xFFFFFF) ~= 0xFFFFFF then
        local color = bit.band(f.color, 0xFFFFFF)
        sc.colors.block(name, function(state, ctx, tint) return tint == 0 and color or -1 end)
    end
    return name
end

------------------------------------------------------------------------------------------------------------------------
-- the world's handlers: FluidBlockWrapper, BlockLiquidWrapper, BlockWrapper, a tile's capability
------------------------------------------------------------------------------------------------------------------------
-- FluidBlockWrapper: a Lua fluid block in the world
local function block_wrapper(b, x, y, z)
    local h = {}
    function h:properties()
        local p = b:filled_percentage(x, y, z) or 0
        if p < 0 then p = -p end
        local amount = floor(f32(BUCKET_VOLUME * p) + 0.5)                -- Math.round(float)
        return { props(amount > 0 and fstack(b.fluid, amount) or nil, BUCKET_VOLUME, false, true) }
    end
    function h:fill(resource, do_fill)
        if not is_fstack(resource) then return 0 end
        return b:place(x, y, z, resource, do_fill)
    end
    function h:drain(what, do_drain)
        if type(what) == "number" then
            if what <= 0 or not b:can_drain(x, y, z) then return nil end
            local sim = b:drain(x, y, z, false)
            if sim and sim.amount <= what then return do_drain and b:drain(x, y, z, true) or sim end
            return nil
        end
        if not is_fstack(what) or not b:can_drain(x, y, z) then return nil end
        local sim = b:drain(x, y, z, false)
        if what:contains_fluid(sim) then return do_drain and b:drain(x, y, z, true) or sim end
        return nil
    end
    return h
end

-- BlockLiquidWrapper: vanilla's water and lava (and a mod's BlockLiquid), a bucket's worth at a source
local function liquid_wrapper(block_id, water, x, y, z)
    local function stack_of(bits, meta)
        if has(bits, WATER_MAT) and meta == 0 then return fstack(WATER, BUCKET_VOLUME) end
        if has(bits, LAVA_MAT) and meta == 0 then return fstack(LAVA, BUCKET_VOLUME) end
        return nil
    end
    local h = {}
    function h:properties()
        local id, meta, bits = at(x, y, z)
        return { props(id == block_id and stack_of(bits, meta) or nil, BUCKET_VOLUME, false, true) }
    end
    function h:fill(resource, do_fill)
        if not is_fstack(resource) or resource.amount < BUCKET_VOLUME then return 0 end
        if do_fill then set(x, y, z, water and 9 or 11, 0, 11) end    -- BlockLiquid.getStaticBlock(material)
        return BUCKET_VOLUME
    end
    function h:drain(what, do_drain)
        local id, meta, bits = at(x, y, z)
        if type(what) == "number" then
            if what < BUCKET_VOLUME or id ~= block_id then return nil end
            local s = stack_of(bits, meta)
            if s and s.amount <= what then
                if do_drain then set(x, y, z, 0, 0, 11) end
                return s
            end
            return nil
        end
        if not is_fstack(what) or what.amount < BUCKET_VOLUME then return nil end
        if id == block_id and meta == 0 then
            local s = stack_of(bits, meta)
            if s and what:contains_fluid(s) then
                if do_drain then set(x, y, z, 0, 0, 11) end
                return s
            end
        end
        return nil
    end
    return h
end

-- BlockWrapper: a fluid whose block is neither (a VoidFluidHandler that places the block for a bucket's worth)
local function plain_wrapper(block_name, x, y, z)
    local h = handlers.void()
    function h:fill(resource, do_fill)
        if not is_fstack(resource) or resource.amount < BUCKET_VOLUME then return 0 end
        if do_fill then
            destroy_on_placement(x, y, z)
            local id = S.fl_block_id(block_name)
            if id then set(x, y, z, id, 0, 11) end
        end
        return BUCKET_VOLUME
    end
    return h
end

-- the tile types' definitions (sc.tiles.register is wrapped to keep them): a tile's fluid_handler(tile, side)
local tile_defs = {}
do
    local orig = sc.tiles.register
    sc.tiles.register = function(def)
        local id = orig(def)
        if type(id) == "string" then tile_defs[id] = { def = def, mod = S.cur_mod() } end
        return id
    end
end

local SIDE_NAMES = { down = true, up = true, north = true, south = true, west = true, east = true }

-- FluidUtil.getFluidHandler(world, pos, side): the tile entity's capability, else the fluid block's wrapper
local function world_handler(x, y, z, side)
    if side ~= nil and not SIDE_NAMES[side] then error("a side is down, up, north, south, west or east", 3) end
    settle()
    local tile = sc.tiles.get(x, y, z)
    if tile then
        local t = tile_defs[tile.id]
        if t and type(t.def.fluid_handler) == "function" then
            local h = t.def.fluid_handler(tile, side)
            if h then return h end
        end
    end
    local id, _, bits = at(x, y, z)
    local b = by_id[id]
    if b then return block_wrapper(b, x, y, z) end
    if has(bits, BLOCK_LIQUID) and (has(bits, WATER_MAT) or has(bits, LAVA_MAT)) then
        return liquid_wrapper(id, has(bits, WATER_MAT), x, y, z)
    end
    return nil
end

-- getFluidBlockHandler(fluid, world, pos): the handler that places the fluid's block
local function fluid_block_handler(f, x, y, z)
    settle()
    local b = fluid_blocks[f.block]
    if b and b.id then return block_wrapper(b, x, y, z) end
    if f.block == "minecraft:water" or f.block == "minecraft:flowing_water" then return liquid_wrapper(8, true, x, y, z) end
    if f.block == "minecraft:lava" or f.block == "minecraft:flowing_lava" then return liquid_wrapper(10, false, x, y, z) end
    return plain_wrapper(f.block, x, y, z)
end

------------------------------------------------------------------------------------------------------------------------
-- item stacks: IFluidHandlerItem (FluidBucketWrapper, FluidHandlerItemStack and a mod's own)
------------------------------------------------------------------------------------------------------------------------
local item_handlers = {}           -- "mod:item" -> fn(stack) -> handler
local EMPTY = function() return { item = "minecraft:air", count = 0, damage = 0 } end

local function stack_of(v)
    if type(v) == "string" then
        local name, dmg = v:match("^([^@]+)@?(%d*)$")
        return { item = name, count = 1, damage = tonumber(dmg) or 0 }
    end
    return v
end
local function stack_empty(s) return type(s) ~= "table" or (s.count or 1) <= 0 or s.item == nil or s.item == "minecraft:air" end
local function copy_size(s, n) local c = copy(s); c.count = n; return c end   -- ItemHandlerHelper.copyStackWithSize
local function item_name(s)
    local n = s.item
    if n and not n:find(":", 1, true) then n = "minecraft:" .. n end
    return n
end

-- FluidUtil.getFilledBucket
local function filled_bucket(fs)
    local f = fs.fluid
    if is_empty_table(fs.tag) then
        if f == WATER then return { item = "minecraft:water_bucket", count = 1, damage = 0 } end
        if f == LAVA then return { item = "minecraft:lava_bucket", count = 1, damage = 0 } end
        if f.name == "milk" then return { item = "minecraft:milk_bucket", count = 1, damage = 0 } end
    end
    if bucket_items[f.name] then return { item = bucket_items[f.name], count = 1, damage = 0 } end
    return EMPTY()
end

-- FluidBucketWrapper: vanilla's buckets and each Lua fluid's own
local function bucket_wrapper(stack)
    local h = { stack = stack }
    function h:container() return self.stack end
    function h:fluid()
        local n = item_name(self.stack)
        if n == "minecraft:water_bucket" then return fstack(WATER, BUCKET_VOLUME) end
        if n == "minecraft:lava_bucket" then return fstack(LAVA, BUCKET_VOLUME) end
        if n == "minecraft:milk_bucket" then return fstack("milk", BUCKET_VOLUME) end
        local fname = bucket_of_item[n]
        return fname and fstack(fname, BUCKET_VOLUME) or nil
    end
    function h:can_fill_type(fs)
        local f = fs.fluid
        if f == WATER or f == LAVA or f.name == "milk" then return true end
        return bucket_items[f.name] ~= nil
    end
    function h:set_fluid(fs)
        if fs == nil then self.stack = { item = "minecraft:bucket", count = 1, damage = 0 }
        else self.stack = filled_bucket(fs) end
    end
    function h:properties() return { props(self:fluid(), BUCKET_VOLUME, true, true) } end
    function h:fill(resource, do_fill)
        if self.stack.count ~= 1 or not is_fstack(resource) or resource.amount < BUCKET_VOLUME or
           item_name(self.stack) == "minecraft:milk_bucket" or self:fluid() ~= nil or not self:can_fill_type(resource) then
            return 0
        end
        if do_fill then self:set_fluid(resource) end
        return BUCKET_VOLUME
    end
    function h:drain(what, do_drain)
        if self.stack.count ~= 1 then return nil end
        if type(what) == "number" then
            if what < BUCKET_VOLUME then return nil end
        elseif not is_fstack(what) or what.amount < BUCKET_VOLUME then return nil end
        local fs = self:fluid()
        if fs ~= nil and (type(what) == "number" or fs:is_fluid_equal(what)) then
            if do_drain then self:set_fluid(nil) end
            return fs
        end
        return nil
    end
    return h
end
for _, n in ipairs({ "minecraft:bucket", "minecraft:water_bucket", "minecraft:lava_bucket", "minecraft:milk_bucket" }) do
    item_handlers[n] = bucket_wrapper
end

-- FluidHandlerItemStack (and its Simple form, a container filled or emptied whole): the contents in the stack's tag
-- under "Fluid"; empty = "consume" (Consumable: the container is used up) or an item (SwapEmpty: it becomes that)
local function itemstack_handler(stack, def)
    local h = { stack = stack }
    function h:container() return self.stack end
    function h:fluid()
        local t = self.stack.tag
        if type(t) ~= "table" or t.Fluid == nil then return nil end
        return load_stack(t.Fluid)
    end
    function h:set_fluid(fs)
        if type(self.stack.tag) ~= "table" then self.stack.tag = {} end
        self.stack.tag.Fluid = fs:write({})
    end
    function h:set_empty()
        if type(self.stack.tag) == "table" then
            self.stack.tag.Fluid = nil
            if next(self.stack.tag) == nil then self.stack.tag = nil end
        end
        if def.empty == "consume" then self.stack.count = self.stack.count - 1
        elseif type(def.empty) == "string" then self.stack = stack_of(def.empty) end
    end
    function h:can_fill_type(fs) return not def.can_fill or def.can_fill(fs) ~= false end
    function h:can_drain_type(fs) return not def.can_drain or def.can_drain(fs) ~= false end
    function h:properties() return { props(self:fluid(), def.capacity, true, true) } end
    function h:fill(resource, do_fill)
        if self.stack.count ~= 1 or not is_fstack(resource) or resource.amount <= 0 or not self:can_fill_type(resource) then return 0 end
        local contained = self:fluid()
        if contained == nil then
            local n = min(def.capacity, resource.amount)
            if def.simple and n ~= def.capacity then return 0 end
            if do_fill then local filled = resource:copy(); filled.amount = n; self:set_fluid(filled) end
            return n
        end
        if def.simple then return 0 end
        if contained:is_fluid_equal(resource) then
            local n = min(def.capacity - contained.amount, resource.amount)
            if do_fill and n > 0 then contained.amount = contained.amount + n; self:set_fluid(contained) end
            return n
        end
        return 0
    end
    function h:drain(what, do_drain)
        if self.stack.count ~= 1 then return nil end
        if type(what) ~= "number" then
            if not is_fstack(what) or what.amount <= 0 or not what:is_fluid_equal(self:fluid()) then return nil end
            what = what.amount
        end
        if what <= 0 then return nil end
        local contained = self:fluid()
        if contained == nil or contained.amount <= 0 or not self:can_drain_type(contained) then return nil end
        local n = min(contained.amount, what)
        if def.simple then
            if n ~= def.capacity then return nil end
            local drained = contained:copy()
            if do_drain then self:set_empty() end
            return drained
        end
        local drained = contained:copy()
        drained.amount = n
        if do_drain then
            contained.amount = contained.amount - n
            if contained.amount == 0 then self:set_empty() else self:set_fluid(contained) end
        end
        return drained
    end
    return h
end

-- FluidUtil.getFluidHandler(stack): the stack's IFluidHandlerItem, or nil
local function item_handler(stack)
    stack = stack_of(stack)
    if stack_empty(stack) then return nil end
    local fn = item_handlers[item_name(stack)]
    if not fn then return nil end
    local h = fn(stack)
    if h and not h.container then h.container = function(self) return self.stack or stack end end
    return h
end

------------------------------------------------------------------------------------------------------------------------
-- FluidUtil
------------------------------------------------------------------------------------------------------------------------
local U = {}

-- tryFluidTransfer(destination, source, maxAmount | resource, doTransfer)
local function transfer_internal(dest, src, drainable, do_transfer)
    local n = dest:fill(drainable, false)
    if n > 0 then
        if do_transfer then
            local drained = src:drain(n, true)
            if drained then
                drained.amount = dest:fill(drained, true)
                return drained
            end
        else
            drainable.amount = n
            return drainable
        end
    end
    return nil
end
function U.try_fluid_transfer(dest, src, what, do_transfer)
    local drainable = src:drain(what, false)
    if type(what) == "number" then
        if drainable and drainable.amount > 0 then return transfer_internal(dest, src, drainable, do_transfer) end
        return nil
    end
    if drainable and drainable.amount > 0 and what:is_fluid_equal(drainable) then
        return transfer_internal(dest, src, drainable, do_transfer)
    end
    return nil
end

local function player_sound(player, sound)
    local _, px, py, pz = S.fl_player(player)
    S.fl_sound(px, py + 0.5, pz, sound)
end

-- tryFillContainer(container, source, maxAmount, player, doFill): the filled container, or nil (FAILURE)
function U.try_fill_container(container, source, max_amount, player, do_fill)
    local h = item_handler(copy_size(stack_of(container), 1))
    if not h then return nil end
    local sim = U.try_fluid_transfer(h, source, max_amount, false)
    if not sim then return nil end
    if do_fill then
        U.try_fluid_transfer(h, source, max_amount, true)
        if player then player_sound(player, sim.fluid:fill_sound(sim)) end
    else
        h:fill(sim, true)
    end
    return h:container()
end

-- tryEmptyContainer(container, destination, maxAmount, player, doDrain)
function U.try_empty_container(container, dest, max_amount, player, do_drain)
    local h = item_handler(copy_size(stack_of(container), 1))
    if not h then return nil end
    if do_drain then
        local t = U.try_fluid_transfer(dest, h, max_amount, true)
        if not t then return nil end
        if player then player_sound(player, t.fluid:empty_sound(t)) end
        return h:container()
    end
    local sim = U.try_fluid_transfer(dest, h, max_amount, false)
    if not sim then return nil end
    h:drain(sim, true)
    return h:container()
end

-- tryFillContainerAndStow / tryEmptyContainerAndStow: a stack of several containers fills one and stows it in the
-- player's inventory; in creative the held item does not change
local function and_stow(try, container, handler, player, max_amount, doit)
    container = stack_of(container)
    if stack_empty(container) then return nil end
    if player and S.fl_player(player) then
        local r = try(container, handler, max_amount, player, doit)
        if r then return container end
    elseif container.count == 1 then
        local r = try(container, handler, max_amount, player, doit)
        if r then return r end
    else
        local sim = try(container, handler, max_amount, player, false)
        if sim then
            local rest = player and S.fl_insert(player, sim, true) or sim
            if stack_empty(rest) or player then
                local real = try(container, handler, max_amount, player, doit)
                rest = player and S.fl_insert(player, real, not doit) or real
                if not stack_empty(rest) and player and doit then S.fl_give(player, rest) end
                local c = copy(container)
                c.count = c.count - 1
                return c
            end
        end
    end
    return nil
end
function U.try_fill_container_and_stow(container, source, player, max_amount, do_fill)
    return and_stow(U.try_fill_container, container, source, player, max_amount or INT_MAX, do_fill ~= false)
end
function U.try_empty_container_and_stow(container, dest, player, max_amount, do_drain)
    return and_stow(U.try_empty_container, container, dest, player, max_amount or INT_MAX, do_drain ~= false)
end

-- interactWithFluidHandler(player, hand, x, y, z [, side]) or (player, hand, handler): the held container filled
-- from the handler, else emptied into it; true when either happened
function U.interact(player, hand, a, b, c, side)
    local handler = a
    if type(a) == "number" then handler = world_handler(a, b, c, side) end
    if not handler then return false end
    hand = hand or "main_hand"
    local held = S.fl_hand(player, hand)
    if stack_empty(held) then return false end
    local r = U.try_fill_container_and_stow(held, handler, player, INT_MAX, true)
    if not r then r = U.try_empty_container_and_stow(held, handler, player, INT_MAX, true) end
    if r then S.fl_set_hand(player, hand, r); return true end
    return false
end

-- getFluidHandler(stack) or (x, y, z [, side])
function U.get_fluid_handler(a, b, c, side)
    if type(a) == "number" then return world_handler(a, b, c, side) end
    return item_handler(a)
end

-- getFluidContained(stack): what a container holds (simulated drain of everything)
get_fluid_contained = function(container)
    container = stack_of(container)
    if stack_empty(container) then return nil end
    local h = item_handler(copy_size(container, 1))
    return h and h:drain(INT_MAX, false) or nil
end
U.get_fluid_contained = get_fluid_contained

-- tryPickUpFluid(emptyContainer, player, x, y, z [, side]): a fluid block or BlockLiquid's fluid into the container
function U.try_pick_up_fluid(container, player, x, y, z, side)
    container = stack_of(container)
    if stack_empty(container) or not x then return nil end
    settle()
    local id, _, bits = at(x, y, z)
    if by_id[id] or has(bits, BLOCK_LIQUID) then
        local h = world_handler(x, y, z, side)
        if h then return U.try_fill_container(container, h, INT_MAX, player, true) end
    end
    return nil
end

-- tryPlaceFluid(player, x, y, z, container | handler, resource): the fluid into the world, displacing what a fluid
-- may; with a container, the emptied container (or nil); with a handler, true when placed
local function place_fluid(player, x, y, z, src, resource)
    if not is_fstack(resource) then return false end
    local f = resource.fluid
    if not f or not f:placeable() then return false end
    if src:drain(resource, false) == nil then return false end
    local _, _, bits = at(x, y, z)
    if not has(bits, AIR) and has(bits, SOLID) and not has(bits, REPLACEABLE) then return false end
    local _, _, nether = S.fl_world()
    if nether and f:does_vaporize(resource) then
        local result = src:drain(resource, true)
        if result then
            result.fluid:vaporize(player, x, y, z, result)
            return true
        end
    else
        local h = fluid_block_handler(f, x, y, z)
        if U.try_fluid_transfer(h, src, resource, true) then
            S.fl_sound(x + 0.5, y + 0.5, z + 0.5, f:empty_sound(resource), player)
            return true
        end
    end
    return false
end
function U.try_place_fluid(player, x, y, z, src, resource)
    if type(src) == "string" or (type(src) == "table" and src.item ~= nil and not src.fill) then
        local h = item_handler(copy_size(stack_of(src), 1))
        if h and place_fluid(player, x, y, z, h, resource) then return h:container() end
        return nil
    end
    return place_fluid(player, x, y, z, src, resource)
end
U.destroy_block_on_fluid_placement = destroy_on_placement
U.get_filled_bucket = filled_bucket

-- the vanilla bucket against a Lua fluid's source (mod_lua_fluid.c bucket_listener: UniversalBucket.onFillBucket)
function G.fluid_fill_bucket(player, x, y, z)
    return U.try_pick_up_fluid({ item = "minecraft:bucket", count = 1, damage = 0 }, player, x, y, z, nil)
end

-- a Lua fluid's bucket in the hand: UniversalBucket.onItemRightClick - the fluid poured where the player looks
local function bucket_use(fname, item)
    return function(e)
        local fs = fstack(fname, BUCKET_VOLUME)
        if not fs or not e.player then return false end
        local x, y, z, face = S.fl_ray(e.player, false)
        if not x then return false end
        local held = S.fl_hand(e.player, e.hand)
        if S.fl_modifiable(x, z) then
            local n = NORMAL[face]
            local tx, ty, tz = x + n[1], y + n[2], z + n[3]
            if S.fl_can_edit(e.player, tx, ty, tz, face, held) then
                local result = U.try_place_fluid(e.player, tx, ty, tz, held, fs)
                if result and not S.fl_player(e.player) then
                    S.fl_stat(e.player, item)
                    held.count = held.count - 1
                    local empty = not stack_empty(result) and copy(result) or { item = item, count = 1, damage = 0 }
                    if held.count <= 0 then S.fl_set_hand(e.player, e.hand, empty)
                    else S.fl_give(e.player, empty); S.fl_set_hand(e.player, e.hand, held) end
                    return true
                end
                return result ~= nil
            end
        end
        return false
    end
end

------------------------------------------------------------------------------------------------------------------------
-- sc.fluids
------------------------------------------------------------------------------------------------------------------------
local F = {}
sc.fluids = F
F.WATER, F.LAVA = WATER, LAVA
F.BUCKET_VOLUME = BUCKET_VOLUME
F.handlers = handlers
F.util = U

-- FluidRegistry.registerFluid with a Fluid built from def: {name, still, flowing, overlay, density, viscosity,
-- temperature, luminosity, gaseous, rarity, color, fill_sound, empty_sound, unlocalized, display_name, block, bucket}
-- -> the fluid of the name (the first one registered under it), and whether this one is it
function F.register(def)
    need_loading("sc.fluids.register")
    if type(def) ~= "table" or type(def.name) ~= "string" or def.name == "" then error("sc.fluids.register{name, still, flowing, ...}", 2) end
    if def.rarity and not RARITIES[def.rarity] then error("sc.fluids.register: rarity is common, uncommon, rare or epic", 2) end
    local mod = S.cur_mod()
    local n = def.name:lower()
    def.still = def.still or ("blocks/" .. mod .. "/" .. n .. "_still")
    def.flowing = def.flowing or ("blocks/" .. mod .. "/" .. n .. "_flow")
    local f = new_fluid(def, mod)
    local is_default = register_fluid(f, mod)
    local reg = fluids[f.name]
    if is_default then
        if type(def.block) == "table" then
            local bd = copy(def.block)
            bd.fluid = f
            bd.name = bd.name or n
            fluid_block(bd)
        elseif type(def.block) == "string" then
            f:set_block(full(def.block))
        end
        if def.bucket then
            -- FluidRegistry.addBucketForFluid: this fluid's own bucket item (UniversalBucket's, one item per fluid)
            local bname = type(def.bucket) == "table" and def.bucket.name or (n .. "_bucket")
            local bdef = type(def.bucket) == "table" and copy(def.bucket) or {}
            bdef.name = bname
            bdef.display_name = bdef.display_name or ((def.display_name or n) .. " Bucket")
            bdef.texture = bdef.texture or bname
            bdef.max_stack = 1
            bdef.creative_tab = bdef.creative_tab or "misc"
            local item = mod .. ":" .. bname
            bdef.on_use = bucket_use(f.name, item)
            sc.items.register(bdef)
            bucket_items[f.name] = item
            bucket_of_item[item] = f.name
            item_handlers[item] = bucket_wrapper
            S.fl_bucket()
        end
    end
    return reg, is_default
end
F.block = function(def) return fluid_block(def) end
function F.block_info(name) settle(); return fluid_blocks[full(name)] end
function F.get(name) return fluids[tostring(name):lower()] end
function F.is_registered(f)
    if type(f) == "string" then return fluids[f:lower()] ~= nil end
    return getmetatable(f) == Fluid and fluids[f.name] ~= nil
end
function F.registered()
    local r = {}
    for k, v in pairs(fluids) do r[k] = v end
    return r
end
function F.id(f) f = fluid_arg(f); return f and fluid_ids[f] or -1 end
function F.max_id() return max_id end
function F.default_name(f) for k, v in pairs(masters) do if v == f then return k end end end
function F.for_block(name)
    local id = S.fl_block_id(name)
    return id and fluid_for_id(id) or nil
end
function F.stack(f, amount, tag) return fstack(f, amount, tag) end
F.load_stack = load_stack
function F.has_bucket(f) f = fluid_arg(f); return f ~= nil and bucket_items[f.name] ~= nil end
function F.bucket_fluids()
    local r = {}
    for _, n in ipairs(sorted_keys(bucket_items)) do r[#r + 1] = fluids[n] end
    return r
end
function F.bucket_item(f) f = fluid_arg(f); return f and bucket_items[f.name] end
F.tank = new_tank
F.density = function(x, y, z) return density_at(x, y, z) end           -- BlockFluidBase.getDensity(world, pos)
F.temperature = function(x, y, z) return temperature_at(x, y, z) end   -- getTemperature(world, pos)
-- sc.fluids.container{item, capacity, simple, empty, can_fill, can_drain}: the item's IFluidHandlerItem is a
-- FluidHandlerItemStack (FluidHandlerItemStackSimple with simple)
function F.container(def)
    need_loading("sc.fluids.container")
    if type(def) ~= "table" or type(def.item) ~= "string" or type(def.capacity) ~= "number" then
        error("sc.fluids.container{item, capacity, ...}", 2)
    end
    local d = { capacity = floor(def.capacity), simple = def.simple and true or false, empty = def.empty,
                can_fill = def.can_fill, can_drain = def.can_drain }
    if type(d.empty) == "string" and d.empty ~= "consume" then d.empty = full(d.empty) end
    item_handlers[full(def.item)] = function(stack) return itemstack_handler(stack, d) end
end
-- sc.fluids.item_handler(items, fn(stack) -> handler): a mod's own IFluidHandlerItem for its items
function F.item_handler(items, fn)
    if type(items) == "string" then items = { items } end
    if type(fn) ~= "function" then error("sc.fluids.item_handler(items, function(stack) -> handler)", 2) end
    for _, i in ipairs(items) do item_handlers[full(i)] = fn end
end
-- FluidEvent: sc.fluids.on("filling" | "draining" | "spilled" | "motion", fn(e))
function F.on(kind, fn)
    if not fluid_listeners[kind] then error("a fluid event is filling, draining, spilled or motion", 2) end
    table.insert(fluid_listeners[kind], { fn = fn, mod = S.cur_mod() })
end
-- FluidEvent.fireEvent for a mod's own spills and motions
function F.fire(kind, fluid, x, y, z, amount)
    if not fluid_listeners[kind] then error("a fluid event is filling, draining, spilled or motion", 2) end
    fire_fluid_event(kind, fluid, { x = x, y = y, z = z, dimension = cur_dim() }, nil, amount)
end

on("lifecycle", function(phase)
    if phase == "ready" then settle(); S.fl_hook() end
end)
on("world", function(dim, op)
    if op == "load" then settle(); S.fl_hook() end
end)
