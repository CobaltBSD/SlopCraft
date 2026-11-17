-- tests/luafluid/lfl: the mod tests/test_luafluid.c loads. sc.fluids used the way a mod uses it: a classic fluid with
-- a bucket, a finite one, a gas without a block, a tank in a tile entity and a canister. What needs no world is
-- asserted here (a failed assert fails the load); the rest runs through /lfl <what>, which answers with what it saw.
local U = sc.fluids.util

-- FluidRegistry: water and lava first, as Forge registers them, then the mod's own
local ACID, acid_new = sc.fluids.register {
    name = "acid", density = 1200, viscosity = 1000, temperature = 320, color = 0xFF40FF40, luminosity = 6, display_name = "Acid",
    block = { kind = "classic", quanta = 4 }, bucket = true,
}
local GOO = sc.fluids.register { name = "goo", density = 2000, viscosity = 400, color = 0x80C08040,   -- translucent
                                 block = { kind = "finite", quanta = 8 } }
local GAS = sc.fluids.register { name = "Lfl_Gas", density = -10, gaseous = true, rarity = "rare" }
assert(acid_new and sc.fluids.get("acid") == ACID, "registerFluid")
assert(sc.fluids.WATER.name == "water" and sc.fluids.id("water") == 1 and sc.fluids.id("lava") == 2, "WATER and LAVA are 1 and 2")
assert(sc.fluids.LAVA.density == 3000 and sc.fluids.LAVA.luminosity == 15 and sc.fluids.LAVA.viscosity == 6000, "LAVA's numbers")
assert(sc.fluids.WATER.still == "blocks/water_still" and sc.fluids.WATER:unlocalized_name() == "fluid.tile.water", "WATER's textures and name")
assert(sc.fluids.id(ACID) == 3 and sc.fluids.id(GOO) == 4 and sc.fluids.max_id() == 5, "the next numbers")
assert(GAS.name == "lfl_gas" and sc.fluids.is_registered("lfl_gas") and GAS:lighter_than_air() and not GAS:placeable(), "a gas")
assert(ACID.block == "lfl:acid" and ACID:placeable() and ACID:fill_sound() == "item.bucket.fill", "the fluid's block")
local again, again_new = sc.fluids.register { name = "acid", density = 5 }
assert(again == ACID and again_new == false and ACID.density == 1200, "a name registered twice keeps the first")
assert(sc.fluids.has_bucket(ACID) and not sc.fluids.has_bucket(GOO) and sc.fluids.bucket_item(ACID).item == "forge:bucketfilled" and
       sc.fluids.bucket_item(ACID).tag.FluidName == "acid" and sc.fluids.bucket_item(ACID).tag.Amount == 1000 and
       sc.fluids.bucket_item(GOO) == nil and sc.fluids.universal_bucket_enabled(), "the universal bucket")

-- AttachCapabilitiesEvent<ItemStack>: a provider attached to a vanilla item's stacks (none for damage 1), a second
-- one after it, and one on a bucket - whose own FluidBucketWrapper still answers first
local function tank_of(label)
    return { label = label, fill = function() return 0 end, drain = function() return nil end, properties = function() return {} end }
end
sc.fluids.item_handler("minecraft:stick", function(stack) if stack.damage == 1 then return nil end return tank_of("first") end)
sc.fluids.item_handler("minecraft:stick", function(stack) return tank_of("second") end)
sc.fluids.item_handler("minecraft:bucket", function(stack) return tank_of("attached") end)
assert(U.get_fluid_handler({ item = "minecraft:stick", count = 1, damage = 0 }).label == "first" and
       U.get_fluid_handler({ item = "minecraft:stick", count = 1, damage = 1 }).label == "second" and
       U.get_fluid_handler({ item = "minecraft:bucket", count = 1, damage = 0 }).label == nil and
       U.get_fluid_handler({ item = "minecraft:dirt", count = 1, damage = 0 }) == nil, "attached item providers, in order")
-- FluidRegistry.addBucketForFluid on a fluid without one; a fluid that is not its name's default gets none
assert(not sc.fluids.has_bucket(GOO) and sc.fluids.is_default(GOO), "goo: a default with no bucket")

-- FluidStack and its NBT
local s = sc.fluids.stack("acid", 500, { heat = 3 })
local t = s:write()
assert(t.FluidName == "acid" and t.Amount == 500 and t.Tag.heat == 3, "writeToNBT")
local back = sc.fluids.load_stack(t)
assert(back:is_identical(s) and back ~= s and back.tag ~= s.tag, "loadFluidStackFromNBT")
assert(not back:is_fluid_equal(sc.fluids.stack("acid", 500)) and back:contains_fluid(sc.fluids.stack("acid", 400, { heat = 3 })), "tags compared")
assert(sc.fluids.stack("nothing", 1) == nil and sc.fluids.load_stack({ FluidName = "nothing", Amount = 1 }) == nil, "unregistered")

-- FluidTank
local tank = sc.fluids.tank(1000)
assert(tank:fill(sc.fluids.stack("acid", 600), true) == 600, "fill")
assert(tank:fill(sc.fluids.stack("water", 100), true) == 0, "another fluid does not mix")
assert(tank:fill(sc.fluids.stack("acid", 600), false) == 400 and tank:amount() == 600, "a simulated fill")
local d = tank:drain(250, true)
assert(d.amount == 250 and d.fluid == ACID and tank:amount() == 350, "drain(max)")
assert(tank:drain(sc.fluids.stack("water", 10), true) == nil, "drain(other fluid)")
assert(tank:drain(sc.fluids.stack("acid", 1000), false).amount == 350, "drain(resource) gives what there is")
local p = tank:properties()[1]
assert(p.capacity == 1000 and p.contents.amount == 350 and p.can_fill and p.can_drain, "getTankProperties")
local store = {}
local t2 = sc.fluids.tank(1000, store)
t2:fill(sc.fluids.stack("acid", 300), true)
assert(store.FluidName == "acid" and store.Amount == 300, "the tank's saved form kept in its store")
local t3 = sc.fluids.tank(1000, store)
assert(t3:amount() == 300 and t3:drain(300, true).amount == 300 and store.Empty == "" and store.FluidName == nil, "read back, emptied")

-- a canister (FluidHandlerItemStack) and the buckets (FluidBucketWrapper)
sc.items.register { name = "canister", max_stack = 16 }
sc.fluids.container { item = "canister", capacity = 4000 }
local src = sc.fluids.tank(8000, nil, sc.fluids.stack("acid", 5000))
local can = U.try_fill_container({ item = "lfl:canister", count = 1 }, src, 2500, nil, true)
assert(can and can.tag.Fluid.Amount == 2500 and src:amount() == 2500, "tryFillContainer")
assert(U.get_fluid_contained(can).amount == 2500, "getFluidContained")
local emptied = U.try_empty_container(can, sc.fluids.tank(1000), 99999, nil, true)
assert(emptied and emptied.tag.Fluid.Amount == 1500, "tryEmptyContainer")
local filled = U.try_fill_container("minecraft:bucket", src, 99999, nil, true)
assert(filled and filled.item == "forge:bucketfilled" and filled.tag.FluidName == "acid" and src:amount() == 1500,
       "an empty bucket filled with acid: the universal bucket with the acid in its tag")
assert(U.get_fluid_contained(filled).fluid == ACID and U.get_fluid_contained({ item = "forge:bucketfilled", count = 1 }) == nil,
       "FluidBucketWrapper over the universal bucket reads its tag")
assert(U.try_fill_container("minecraft:bucket", sc.fluids.tank(1000, nil, sc.fluids.stack("goo", 1000)), 1000, nil, true) == nil,
       "goo has no bucket")
assert(U.get_fluid_contained("minecraft:water_bucket").fluid == sc.fluids.WATER, "a water bucket holds water")
assert(U.get_filled_bucket(sc.fluids.stack("lava", 1000)).item == "minecraft:lava_bucket", "getFilledBucket")
local concat = sc.fluids.handlers.concatenate(sc.fluids.tank(100), sc.fluids.tank(100))
assert(concat:fill(sc.fluids.stack("acid", 150), true) == 150 and concat:drain(120, true).amount == 120, "FluidHandlerConcatenate")

-- a tank as a tile entity's capability, on every side but the bottom
sc.blocks.register { name = "tank", material = "glass", opaque = false }
local events = {}
sc.fluids.on("filling", function(e) events[#events + 1] = "fill " .. e.amount end)
sc.tiles.register {
    id = "tank", blocks = { "lfl:tank" },
    on_load = function(tile) tile.data.tank = tile.data.tank or {} end,
    fluid_handler = function(tile, side)
        if side == "down" then return nil end
        tile.data.tank = tile.data.tank or {}
        return sc.fluids.tank(4000, tile.data.tank):set_tile(tile)
    end,
}

-- TileFluidHandler: one tank of two buckets on every side, saved at the root of the tile's record
sc.blocks.register { name = "jar", material = "glass", opaque = false }
sc.tiles.register { id = "jar", blocks = { "lfl:jar" }, fluid_handler = sc.fluids.tile_handler(2000) }

local function n(v) return tonumber(v) end
local function fmt(v) return string.format("%.4f", v) end
sc.commands.register {
    name = "lfl", permission = 0,
    run = function(ctx)
        local a = ctx.args
        local what = a[1]
        if what == "tankfill" then
            local h = U.get_fluid_handler(n(a[2]), n(a[3]), n(a[4]), "up")
            if not h then return "nil" end
            return tostring(h:fill(sc.fluids.stack("acid", n(a[5])), true)) .. " " .. table.concat(events, ",")
        elseif what == "tankdrain" then
            local h = U.get_fluid_handler(n(a[2]), n(a[3]), n(a[4]), "north")
            local r = h and h:drain(n(a[5]), true)
            return r and tostring(r.amount) .. " " .. sc.tiles.get(n(a[2]), n(a[3]), n(a[4])).data.tank.Amount or "nil"
        elseif what == "jarfill" then
            local h = U.get_fluid_handler(n(a[2]), n(a[3]), n(a[4]), a[6] or "west")
            return tostring(h:fill(sc.fluids.stack("acid", n(a[5])), true))
        elseif what == "jaramount" then
            local p = U.get_fluid_handler(n(a[2]), n(a[3]), n(a[4]), "down"):properties()[1]
            return (p.contents and p.contents.fluid.name .. ":" .. p.contents.amount or "empty") .. " " .. p.capacity
        elseif what == "tankdown" then
            return tostring(U.get_fluid_handler(n(a[2]), n(a[3]), n(a[4]), "down"))
        elseif what == "pickup" then
            local r = U.try_pick_up_fluid("minecraft:bucket", nil, n(a[2]), n(a[3]), n(a[4]))
            return r and r.item or "nil"
        elseif what == "pour" then
            local r = U.try_place_fluid(nil, n(a[2]), n(a[3]), n(a[4]), sc.fluids.bucket_item("acid"), sc.fluids.stack("acid", 1000))
            return r and r.item or "nil"
        elseif what == "goo" then        -- a finite block's place: a quarter bucket in, what it took back out
            local h = U.get_fluid_handler(n(a[2]), n(a[3]), n(a[4]))
            local put = sc.fluids.block_info("goo"):place(n(a[2]), n(a[3]), n(a[4]), sc.fluids.stack("goo", n(a[5])), true)
            local props = U.get_fluid_handler(n(a[2]), n(a[3]), n(a[4])):properties()[1]
            return put .. " " .. (props.contents and props.contents.amount or 0) .. " " .. tostring(h ~= nil)
        elseif what == "filled" then
            local b = sc.fluids.block_info(a[2])
            return fmt(b:filled_percentage(n(a[3]), n(a[4]), n(a[5])))
        elseif what == "flow" then
            local x, y, z = sc.fluids.block_info("acid"):flow_vector(n(a[2]), n(a[3]), n(a[4]))
            return fmt(x) .. " " .. fmt(y) .. " " .. fmt(z)
        elseif what == "nbt" then
            -- through the engine's NBT: the compound written, read back
            local st = sc.fluids.stack("goo", 777, { owner = "lfl", n = 2 })
            local view = sc.nbt.new(st:write())
            local again = sc.fluids.load_stack(view)
            local tk = sc.fluids.tank(1000):read(sc.nbt.new({ Empty = "" }))
            return tostring(again:is_identical(st)) .. " " .. view:type("Amount") .. " " .. view:get("FluidName") .. " " .. tk:amount()
        elseif what == "density" then
            return sc.fluids.density(n(a[2]), n(a[3]), n(a[4])) .. " " .. sc.fluids.temperature(n(a[2]), n(a[3]), n(a[4]))
        elseif what == "java" then       -- a Java mod's fluid block (test_luafluid.c's stand-in for the Forge layer)
            local x, y, z = n(a[2]), n(a[3]), n(a[4])
            local f = sc.fluids.get("jfluid")
            local dens = sc.fluids.density(x, y, z)
            local h = U.get_fluid_handler(x, y, z)
            local p = h and h:properties()[1]
            local temp = sc.fluids.temperature(x, y, z)
            local d = h and h:drain(1000, true)
            local fb = sc.fluids.for_block("minecraft:sponge")
            return (f and f.density or "nil") .. " " .. dens .. " " .. (p and p.contents and p.contents.amount or "nil") .. " " ..
                   (d and d.fluid.name .. ":" .. d.amount or "nil") .. " " .. (fb and fb.name or "nil") .. " " ..
                   sc.fluids.get("water").temperature .. " " .. temp .. " " .. tostring(d and d.tag and d.tag.Heat) .. " " ..
                   tostring(f and f:does_vaporize(sc.fluids.stack("jfluid", 1000)))
        elseif what == "javaplace" then
            local t = sc.fluids.tank(1000)
            t:fill(sc.fluids.stack("jfluid", 1000, { Heat = 3 }), true)
            return tostring(U.try_place_fluid(nil, n(a[2]), n(a[3]), n(a[4]), t, sc.fluids.stack("jfluid", 1000, { Heat = 3 })))
        elseif what == "fluidmap" then   -- FluidHandlerFluidMap over two tanks
            local H = sc.fluids.handlers
            local m = H.fluid_map({ { "acid", sc.fluids.tank(1000) } }):add("goo", sc.fluids.tank(500))
            local a = m:fill(sc.fluids.stack("acid", 800), true)
            local g = m:fill(sc.fluids.stack("goo", 800), true)
            local w = m:fill(sc.fluids.stack("water", 800), true)
            local d1 = m:drain(1000, true)
            local d2 = m:drain(sc.fluids.stack("goo", 100), true)
            return a .. " " .. g .. " " .. w .. " " .. d1.fluid.name .. ":" .. d1.amount .. " " .. d2.fluid.name .. ":" .. d2.amount
                   .. " " .. #m:properties()
        elseif what == "fluidfor" then
            local f = sc.fluids.for_block(a[2])
            return f and f.name or "nil"
        end
        return "?"
    end,
}
