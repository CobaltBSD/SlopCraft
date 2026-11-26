-- The portal suite's mod (tests/test_portal.c copies it into build/tmp/portaltest/mods): sc.portals and sc.regions
-- driven from Lua. /ptest <step> answers a line the C side checks; the asserts here fail the command (an error).

local crossings = {}
sc.on("portal_cross", function(e)
    crossings[#crossings + 1] = ("%d %s %.3f %.3f %.3f"):format(e.portal, e.entity and e.entity.type or "?",
                                                               e.from_x, e.from_y, e.from_z)
end)

local function near(a, b) return math.abs(a - b) < 1e-9 end

sc.commands.register {
    name = "ptest",
    permission = 0,
    run = function(ctx)
        local step = ctx.args[1]
        if step == "add" then
            -- a turned pair: in through a doorway facing west, out of one facing north, twice the size
            local a, b = sc.portals.add { x = 10, y = 202, z = 8.5, facing = "west", width = 1, height = 2, scale = 2,
                                          to = { x = 40.5, y = 203, z = 30, facing = "north" }, pair = true,
                                          tag = "ptest", depth = 4, tint = { 0.25, 0.5, 0.75 } }
            assert(type(a) == "number" and type(b) == "number" and a ~= b, "pair ids")
            local p = sc.portals.get(a)
            assert(p.link == b and sc.portals.get(b).link == a, "linked")
            assert(near(p.width, 1) and near(p.height, 2) and near(p.scale, 2) and p.depth == 4, "sizes")
            assert(near(p.normal[1], -1) and near(p.to.normal[3], -1), "normals")
            local q = sc.portals.get(b)
            assert(near(q.width, 2) and near(q.height, 4) and near(q.scale, 0.5), "the way back is the exit's size")
            -- the centre goes to the centre, a step in goes a scaled step out
            local x, y, z = sc.portals.transform(a, 10, 202, 8.5)
            assert(near(x, 40.5) and near(y, 203) and near(z, 30), "centre")
            local dx, dy, dz = sc.portals.direction(a, 1, 0, 0)
            assert(near(dx, 0) and near(dy, 0) and near(dz, -2), "a step east comes out two steps north")
            local id, t = sc.portals.trace(9, 202, 8.5, 11, 202, 8.5)
            assert(id == a and near(t, 0.5), "trace")
            assert(sc.portals.trace(11, 202, 8.5, 9, 202, 8.5) == nil, "one-sided")
            local m = sc.portals.add { x = 0, y = 210, z = 0, facing = "up", width = 2, height = 2, mirror = true,
                                       tag = "ptest-mirror" }
            assert(sc.portals.get(m).mirror, "mirror")
            local r = sc.regions.add { min = { 0, 200, 40 }, max = { 8, 210, 48 }, gravity = -1, tag = "ptest" }
            assert(sc.regions.at(4, 205, 44).id == r and sc.regions.at(4, 205, 49) == nil, "region")
            assert(near(sc.regions.get(r).roll, 180), "upside down rolls over")
            return ("%d %d %d %d"):format(a, b, m, r)
        elseif step == "set" then
            local id = tonumber(ctx.args[2])
            sc.portals.set(id, { depth = 2, visible = false })
            local p = sc.portals.get(id)
            assert(p.depth == 2 and not p.visible and p.players, "set keeps what it is not given")
            sc.portals.set(id, { visible = true, depth = 4 })
            return "ok"
        elseif step == "list" then
            return ("%d %d %d"):format(#sc.portals.list(), #sc.portals.list(nil, "ptest"), #sc.regions.list())
        elseif step == "crossings" then
            return table.concat(crossings, ";")
        elseif step == "clear" then
            local mirror = sc.portals.list(nil, "ptest-mirror")[1]
            assert(sc.portals.remove(mirror.id) and not sc.portals.remove(mirror.id), "remove once")
            return tostring(sc.portals.clear(nil, "ptest"))
        end
        return false
    end,
}
