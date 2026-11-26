-- tests/test_luaview.c's mod: sc.view and sc.lod. The checks that need nothing but the API are asserts here (a failed
-- one fails the load, which the test sees); the rest run through /lview.

assert(sc.view.VANILLA_MAX == 32 and sc.view.LIMIT == 128, "the view's constants")
assert(sc.view.max_distance() == 32, "vanilla's maximum until a mod raises it")
assert(sc.view.simulation_distance() == 32, "the simulation distance's default")
assert(sc.view.far_detail() == "full", "the far ring's detail is full unless a mod says")

-- the maximum: 32..128, never below vanilla's
assert(sc.view.set_max_distance(200) == 128, "held to the limit")
assert(sc.view.set_max_distance(10) == 32, "never below 32")
assert(sc.view.set_max_distance(96) == 96, "a maximum in between")

-- the distance itself: 2..the maximum
assert(sc.view.set_distance(150) == 96, "held to the maximum")
assert(sc.view.set_distance(1) == 2, "never below 2")
assert(sc.view.set_distance(48) == 48 and sc.view.distance() == 48, "a distance in between")

-- the simulation distance: 3..32
assert(sc.view.set_simulation_distance(50) == 32, "held to 32")
assert(sc.view.set_simulation_distance(1) == 3, "never below 3")
assert(sc.view.set_simulation_distance(16) == 16, "one in between")

-- the far ring's detail
assert(sc.view.set_far_detail("reduced") == "reduced" and sc.view.far_detail() == "reduced", "reduced detail")
assert(not pcall(sc.view.set_far_detail, "high"), "only full or reduced")
assert(sc.view.set_far_detail("full") == "full", "back to full")

local st = sc.view.stats()
assert(st.max == 96 and st.distance == 48 and st.simulation == 16 and st.near <= 32, "the stats' distances")

-- sc.lod: off, 2048 blocks and detail 2 until a mod says otherwise
local s = sc.lod.settings()
assert(s.enabled == false and s.distance == 2048 and s.detail == 2 and s.generator and s.saves, "the horizon's defaults")
s = sc.lod.enable { distance = 100, detail = 9 }
assert(s.enabled and s.distance == sc.lod.MIN_DISTANCE and s.detail == 4, "held to 256 blocks and detail 4")
s = sc.lod.set { distance = 99999, detail = 0, generator = false }
assert(s.enabled and s.distance == sc.lod.MAX_DISTANCE and s.detail == 1 and not s.generator, "held to 16384 and 1")
sc.lod.disable()
assert(sc.lod.settings().enabled == false, "off again")
s = sc.lod.set { enabled = true, distance = 1024, detail = 3, generator = true }
assert(s.enabled and s.distance == 1024 and s.detail == 3, "on through set")
sc.lod.disable()

-- a sampler of the mod's own
local asked = 0
sc.lod.sampler(function(x, z, cell)
    asked = asked + 1
    if x < 0 then return nil end
    return 70 + cell, 0x123456
end)

sc.commands.register {
    name = "lview",
    run = function(ctx)
        local what = ctx.args[1]
        if what == "asked" then return tostring(asked) end
        if what == "nosampler" then sc.lod.sampler(nil) return "ok" end
        if what == "max" then return tostring(sc.view.set_max_distance(tonumber(ctx.args[2]))) end
        if what == "stats" then
            local t = sc.lod.stats()
            return ("%d %d"):format(t.tiles, t.cells_drawn)
        end
        return false
    end,
}
sc.log("sc.view and sc.lod checked")
